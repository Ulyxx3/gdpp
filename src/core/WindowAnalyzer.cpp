#include "WindowAnalyzer.hpp"
#include "PhysicsSim.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace gdpp::core {

    namespace {

        bool simulatePerturbed(
            LevelData const& level,
            SimState state,
            std::vector<TickInput> const& inputs,
            size_t actionIdx,
            uint32_t perturbedTick,
            size_t pairedIdx,
            uint32_t pairedTick,
            uint32_t horizonEndTick
        ) {
            auto effectiveTick = [&](size_t idx) noexcept -> uint32_t {
                if (idx == actionIdx) return perturbedTick;
                if (idx == pairedIdx) return pairedTick;
                return inputs[idx].tick;
            };

            // Find first input at or after state.tick.
            size_t idx = 0;
            bool holding = state.wasHolding;
            while (idx < inputs.size()) {
                uint32_t effTick = effectiveTick(idx);
                if (effTick < state.tick) {
                    if (!inputs[idx].isPlayer2) {
                        holding = inputs[idx].isPress;
                    }
                    ++idx;
                    continue;
                }
                break;
            }

            while (state.tick < horizonEndTick) {
                while (idx < inputs.size()) {
                    uint32_t effTick = effectiveTick(idx);
                    if (effTick <= state.tick) {
                        if (!inputs[idx].isPlayer2) {
                            holding = inputs[idx].isPress;
                        }
                        ++idx;
                    } else {
                        break;
                    }
                }

                PhysicsSim::step(state, level, holding);
                if (state.isDead) {
                    return false;
                }
                if (state.x >= level.levelEndX) {
                    return true;
                }
            }
            return true;
        }

        float computeLocalCps(std::vector<TickInput> const& inputs, size_t actionIdx) noexcept {
            const uint32_t centerTick = inputs[actionIdx].tick;
            // Count PRESSES ONLY over a centered 1.0s sliding window (±120 ticks) so
            // press/release pairs or tiny bursts never report phantom ~19 CPS spikes.
            constexpr uint32_t HALF_WINDOW_TICKS = 120u; // 1.0s total width
            uint32_t presses = 0;
            for (auto const& inp : inputs) {
                if (inp.isPlayer2 || !inp.isPress) continue;
                uint32_t diff = (inp.tick > centerTick) ? (inp.tick - centerTick) : (centerTick - inp.tick);
                if (diff <= HALF_WINDOW_TICKS) {
                    ++presses;
                }
            }
            return static_cast<float>(presses);
        }

    } // namespace

    WindowAnalysisResult WindowAnalyzer::analyze(
        LevelData const& level,
        std::vector<TickInput> const& inputs,
        std::function<void(float progress01)> const& onProgress,
        std::atomic<bool> const* cancelFlag
    ) const {
        WindowAnalysisResult result;
        if (inputs.empty()) {
            return result;
        }

        const uint32_t stride = std::max(1u, m_config.checkpointStrideTicks);
        const uint32_t maxTicks = static_cast<uint32_t>(
            std::ceil(level.levelEndX / (PhysicsSim::horizontalSpeed(0.5f) * PhysicsSim::DT))
        ) + 240u;

        // 1. Baseline pass: capture periodic SimState checkpoints, per-action metadata, and transition ticks.
        std::vector<SimState> checkpoints;
        std::vector<uint32_t> transitionTicks;
        std::vector<ActionWindow> actions;
        actions.reserve(inputs.size());

        SimState state = PhysicsSim::makeInitialState(level);
        checkpoints.push_back(state);

        PlayerMode prevMode = state.mode;
        bool prevFlipped = state.isUpsideDown;
        bool prevMini = state.isMini;
        float prevSpeed = state.speedMult;

        size_t inputIdx = 0;
        bool holding = false;

        std::vector<bool> actionRecorded(inputs.size(), false);
        std::vector<SimState> actionStates(inputs.size());
        actions.resize(inputs.size());

        for (uint32_t t = 0; t < maxTicks; ++t) {
            while (inputIdx < inputs.size() && inputs[inputIdx].tick <= state.tick) {
                if (!actionRecorded[inputIdx]) {
                    actionRecorded[inputIdx] = true;
                    actionStates[inputIdx] = state;
                    actions[inputIdx] = ActionWindow{
                        .tick = inputs[inputIdx].tick,
                        .xPos = state.x,
                        .isPress = inputs[inputIdx].isPress,
                        .windowTicks = 0,
                        .windowMs = 0.f,
                        .localCps = 0.f,
                        .mode = state.mode,
                        .speedMult = state.speedMult,
                        .isTransition = false,
                        .strainValue = 0.f
                    };
                }
                if (!inputs[inputIdx].isPlayer2) {
                    holding = inputs[inputIdx].isPress;
                }
                ++inputIdx;
            }

            PhysicsSim::step(state, level, holding);

            if (state.mode != prevMode || state.isUpsideDown != prevFlipped ||
                state.isMini != prevMini || std::fabs(state.speedMult - prevSpeed) > 1e-3f) {
                transitionTicks.push_back(state.tick);
                prevMode = state.mode;
                prevFlipped = state.isUpsideDown;
                prevMini = state.isMini;
                prevSpeed = state.speedMult;
            }

            if ((state.tick % stride) == 0u) {
                checkpoints.push_back(state);
            }

            if (state.isDead) {
                result.baselineSurvived = false;
                break;
            }
            if (state.x >= level.levelEndX) {
                break;
            }
        }

        // Fill any trailing unrecorded actions cleanly.
        for (size_t i = 0; i < inputs.size(); ++i) {
            if (!actionRecorded[i]) {
                actions[i].tick = inputs[i].tick;
                actions[i].xPos = state.x;
                actions[i].isPress = inputs[i].isPress;
                actions[i].mode = state.mode;
                actions[i].speedMult = state.speedMult;
            }
        }

        // 2. Perturb every input backward & forward to measure exact surviving frame window.
        uint16_t tightest = std::numeric_limits<uint16_t>::max();
        const float msPerTick = static_cast<float>(1000.0 / PHYSICS_TPS);

        for (size_t i = 0; i < inputs.size(); ++i) {
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
                result.cancelled = true;
                return result;
            }

            auto& aw = actions[i];
            if (inputs[i].isPlayer2 || !result.baselineSurvived) {
                aw.windowTicks = 1;
                aw.windowMs = msPerTick;
                continue;
            }

            const uint32_t origTick = inputs[i].tick;
            const size_t noPair = inputs.size();

            // Check paired neighbor release/press so spam inputs don't artificially clip each other to 1-3 ticks.
            size_t nextSame = noPair;
            size_t nextAfter = noPair;
            for (size_t k = i + 1; k < inputs.size(); ++k) {
                if (!inputs[k].isPlayer2) {
                    if (nextSame == noPair) nextSame = k;
                    else { nextAfter = k; break; }
                }
            }
            size_t prevSame = noPair;
            size_t prevBefore = noPair;
            for (size_t k = i; k > 0; --k) {
                if (!inputs[k - 1].isPlayer2) {
                    if (prevSame == noPair) prevSame = k - 1;
                    else { prevBefore = k - 1; break; }
                }
            }

            const bool canShiftNextRelease = inputs[i].isPress && nextSame != noPair && !inputs[nextSame].isPress;
            const bool canPullPrevRelease = inputs[i].isPress && prevSame != noPair && !inputs[prevSame].isPress;

            int32_t maxEarly = static_cast<int32_t>(std::min<uint32_t>(m_config.maxPerturbTicks, origTick));
            int32_t maxLate = static_cast<int32_t>(m_config.maxPerturbTicks);

            // Prevent swapping ordering across adjacent same-player inputs (allowing paired release to shift).
            if (prevSame != noPair) {
                if (canPullPrevRelease) {
                    int32_t prevLimit = (prevBefore != noPair)
                        ? (static_cast<int32_t>(origTick) - static_cast<int32_t>(inputs[prevBefore].tick) - 2)
                        : static_cast<int32_t>(origTick);
                    maxEarly = std::min(maxEarly, std::max(0, prevLimit));
                } else {
                    int32_t gap = static_cast<int32_t>(origTick) - static_cast<int32_t>(inputs[prevSame].tick) - 1;
                    maxEarly = std::min(maxEarly, std::max(0, gap));
                }
            }
            if (nextSame != noPair) {
                if (canShiftNextRelease) {
                    int32_t nextLimit = (nextAfter != noPair)
                        ? (static_cast<int32_t>(inputs[nextAfter].tick) - static_cast<int32_t>(origTick) - 2)
                        : static_cast<int32_t>(m_config.maxPerturbTicks);
                    maxLate = std::min(maxLate, std::max(0, nextLimit));
                } else {
                    int32_t gap = static_cast<int32_t>(inputs[nextSame].tick) - static_cast<int32_t>(origTick) - 1;
                    maxLate = std::min(maxLate, std::max(0, gap));
                }
            }

            const uint32_t rewindTarget = (origTick > static_cast<uint32_t>(maxEarly))
                ? (origTick - static_cast<uint32_t>(maxEarly))
                : 0u;
            size_t cpIdx = std::min<size_t>(rewindTarget / stride, checkpoints.size() - 1u);
            const SimState& cp = checkpoints[cpIdx];
            const uint32_t horizonEnd = origTick + m_config.lookaheadTicks;

            int32_t minSafe = 0;
            bool hitLethalEarly = false;
            for (int32_t d = 1; d <= maxEarly; ++d) {
                uint32_t pTick = origTick - static_cast<uint32_t>(d);
                size_t pIdx = noPair;
                uint32_t pReleaseTick = 0;
                if (canPullPrevRelease && pTick <= inputs[prevSame].tick) {
                    pIdx = prevSame;
                    pReleaseTick = (pTick > 0) ? (pTick - 1u) : 0u;
                }
                if (simulatePerturbed(level, cp, inputs, i, pTick, pIdx, pReleaseTick, horizonEnd)) {
                    minSafe = -d;
                } else {
                    hitLethalEarly = true;
                    break;
                }
            }

            int32_t maxSafe = 0;
            bool hitLethalLate = false;
            for (int32_t d = 1; d <= maxLate; ++d) {
                uint32_t pTick = origTick + static_cast<uint32_t>(d);
                size_t pIdx = noPair;
                uint32_t pReleaseTick = 0;
                if (canShiftNextRelease && pTick >= inputs[nextSame].tick) {
                    pIdx = nextSame;
                    pReleaseTick = pTick + 1u;
                }
                if (simulatePerturbed(level, cp, inputs, i, pTick, pIdx, pReleaseTick, horizonEnd)) {
                    maxSafe = d;
                } else {
                    hitLethalLate = true;
                    break;
                }
            }

            // Credit physical clearance slack if perturbation hit a neighbor boundary without dying.
            int32_t rawWindow = maxSafe - minSafe + 1;
            if (actionRecorded[i] && (!hitLethalEarly || !hitLethalLate)) {
                float dxPerTick = std::max(0.5f, PhysicsSim::horizontalSpeed(actionStates[i].speedMult) * PhysicsSim::DT);
                float clearance = PhysicsSim::minHazardClearance(actionStates[i], level);
                if (clearance > 6.f) {
                    int32_t slackTicks = std::min<int32_t>(16, static_cast<int32_t>(std::floor((clearance - 4.f) / (dxPerTick * 2.5f))));
                    if (!hitLethalEarly && maxEarly < static_cast<int32_t>(m_config.maxPerturbTicks)) {
                        rawWindow += std::min(slackTicks, static_cast<int32_t>(m_config.maxPerturbTicks) - maxEarly);
                    }
                    if (!hitLethalLate && maxLate < static_cast<int32_t>(m_config.maxPerturbTicks)) {
                        rawWindow += std::min(slackTicks, static_cast<int32_t>(m_config.maxPerturbTicks) - maxLate);
                    }
                }
            }

            aw.windowTicks = static_cast<uint16_t>(std::clamp(rawWindow, 1, static_cast<int32_t>(m_config.maxPerturbTicks) * 2 + 1));
            aw.windowMs = static_cast<float>(aw.windowTicks) * msPerTick;
            aw.localCps = computeLocalCps(inputs, i);

            for (uint32_t trTick : transitionTicks) {
                uint32_t dist = (trTick > origTick) ? (trTick - origTick) : (origTick - trTick);
                if (dist <= 120u) {
                    aw.isTransition = true;
                    break;
                }
            }

            result.peakCps = std::max(result.peakCps, aw.localCps);
            tightest = std::min(tightest, aw.windowTicks);

            if (onProgress) {
                onProgress(static_cast<float>(i + 1) / static_cast<float>(inputs.size()));
            }
        }

        result.tightestWindowTicks = (tightest == std::numeric_limits<uint16_t>::max()) ? 0 : tightest;
        result.actions = std::move(actions);
        return result;
    }

    WindowAnalysisResult WindowAnalyzer::analyzeGeometricFallback(
        LevelData const& level,
        float startX
    ) const {
        WindowAnalysisResult result;
        result.baselineSurvived = true;
        if (level.objects.empty()) {
            return result;
        }

        // Collect interactive objects sorted along X.
        std::vector<LevelObject const*> sorted;
        sorted.reserve(level.objects.size());
        for (auto const& obj : level.objects) {
            if (obj.category == ObjectCategory::Portal ||
                obj.category == ObjectCategory::Orb ||
                obj.category == ObjectCategory::Pad ||
                obj.category == ObjectCategory::Hazard ||
                obj.category == ObjectCategory::Solid) {
                sorted.push_back(&obj);
            }
        }
        std::sort(sorted.begin(), sorted.end(), [](LevelObject const* a, LevelObject const* b) {
            return a->x < b->x;
        });

        PlayerMode mode = level.header.startMode;
        float speedMult = level.header.startSpeedMult;
        bool isMini = level.header.startMini;
        bool isFlipped = level.header.startFlipped;
        float lastTransitionX = -10000.f;
        float prevX = 0.f;
        double estTickD = 0.0;

        auto advanceToX = [&](float x) {
            if (x > prevX) {
                float speed = std::max(100.f, PhysicsSim::horizontalSpeed(speedMult));
                estTickD += (static_cast<double>(x - prevX) / static_cast<double>(speed)) * PHYSICS_TPS;
                prevX = x;
            }
        };

        auto isNearTransition = [&](float x) -> bool {
            float speed = std::max(100.f, PhysicsSim::horizontalSpeed(speedMult));
            return std::fabs(x - lastTransitionX) <= speed * 0.5f;
        };

        auto applyPortalMeta = [&](PortalType pt, float x) {
            bool changed = false;
            switch (pt) {
                case PortalType::Cube:   mode = PlayerMode::Cube; changed = true; break;
                case PortalType::Ship:   mode = PlayerMode::Ship; changed = true; break;
                case PortalType::Ball:   mode = PlayerMode::Ball; changed = true; break;
                case PortalType::UFO:    mode = PlayerMode::UFO; changed = true; break;
                case PortalType::Wave:   mode = PlayerMode::Wave; changed = true; break;
                case PortalType::Robot:  mode = PlayerMode::Robot; changed = true; break;
                case PortalType::Spider: mode = PlayerMode::Spider; changed = true; break;
                case PortalType::Swing:  mode = PlayerMode::Swing; changed = true; break;
                case PortalType::GravityNormal:  isFlipped = false; changed = true; break;
                case PortalType::GravityFlipped: isFlipped = true; changed = true; break;
                case PortalType::Mini:       isMini = true; changed = true; break;
                case PortalType::NormalSize: isMini = false; changed = true; break;
                case PortalType::Speed05x: speedMult = 0.5f; changed = true; break;
                case PortalType::Speed1x:  speedMult = 1.0f; changed = true; break;
                case PortalType::Speed2x:  speedMult = 2.0f; changed = true; break;
                case PortalType::Speed3x:  speedMult = 3.0f; changed = true; break;
                case PortalType::Speed4x:  speedMult = 4.0f; changed = true; break;
                default: break;
            }
            if (changed) {
                lastTransitionX = x;
            }
        };

        auto estimateVerticalGap = [&](size_t startIdx, float centerX, float refY) -> float {
            // Find nearest upper & lower hazard/solid bounds around `centerX ± 35`.
            float bestAbove = refY + 240.f;
            float bestBelow = refY - 240.f;
            for (size_t k = startIdx; k > 0; --k) {
                auto const* o = sorted[k - 1u];
                if (o->x < centerX - 35.f) break;
                if (o->category != ObjectCategory::Hazard && o->category != ObjectCategory::Solid) continue;
                if (o->y > refY + 12.f) bestAbove = std::min(bestAbove, o->y);
                else if (o->y < refY - 12.f) bestBelow = std::max(bestBelow, o->y);
            }
            for (size_t k = startIdx; k < sorted.size(); ++k) {
                auto const* o = sorted[k];
                if (o->x > centerX + 35.f) break;
                if (o->category != ObjectCategory::Hazard && o->category != ObjectCategory::Solid) continue;
                if (o->y > refY + 12.f) bestAbove = std::min(bestAbove, o->y);
                else if (o->y < refY - 12.f) bestBelow = std::max(bestBelow, o->y);
            }
            return std::max(15.f, bestAbove - bestBelow);
        };

        (void)isFlipped;
        std::vector<ActionWindow> actions;
        const float msPerTick = static_cast<float>(1000.0 / PHYSICS_TPS);

        bool inCluster = false;
        float clusterStartX = 0.f;
        float clusterEndX = 0.f;
        float clusterSumY = 0.f;
        uint32_t clusterCount = 0;
        size_t clusterRefIdx = 0;

        auto flushCluster = [&]() {
            if (!inCluster || clusterCount == 0) {
                inCluster = false;
                return;
            }
            const float midX = 0.5f * (clusterStartX + clusterEndX);
            const float avgY = clusterSumY / static_cast<float>(clusterCount);
            if (midX > startX) {
                const float span = std::max(0.f, clusterEndX - clusterStartX);
                const float gapY = estimateVerticalGap(clusterRefIdx, midX, avgY);
                const float speedFactor = std::clamp(PhysicsSim::horizontalSpeed(speedMult) / 311.58f, 0.8f, 1.9f);

                // Estimate timing window in 240 TPS ticks from cluster width, speed, and vertical gap.
                float winTicksF = 18.f;
                if (gapY >= 95.f) {
                    if (span >= 55.f || clusterCount >= 3u) {
                        winTicksF = 6.5f; // Ground triple spike in open space
                    } else if (span >= 22.f || clusterCount == 2u) {
                        winTicksF = 12.0f;
                    } else {
                        winTicksF = 18.0f;
                    }
                } else if (gapY >= 60.f) {
                    float gapRatio = (gapY - 60.f) / 35.f;
                    winTicksF = 5.0f + 7.0f * gapRatio;
                    if (span >= 55.f || clusterCount >= 3u) {
                        winTicksF = std::min(winTicksF, 4.5f);
                    }
                } else {
                    float gapRatio = std::clamp((gapY - 22.f) / 38.f, 0.1f, 1.0f);
                    winTicksF = 1.5f + 3.5f * gapRatio;
                }
                if (isMini) {
                    winTicksF *= 0.88f;
                }
                winTicksF /= std::pow(speedFactor, 0.40f);
                uint16_t winTicks = static_cast<uint16_t>(std::clamp(std::lround(winTicksF), 1l, 28l));

                // Recompute tick at midX
                float dtBack = (midX < prevX) ? ((prevX - midX) / std::max(100.f, PhysicsSim::horizontalSpeed(speedMult))) : 0.f;
                uint32_t tick = static_cast<uint32_t>(std::max(0.0, estTickD - dtBack * PHYSICS_TPS));

                actions.push_back(ActionWindow{
                    .tick = tick,
                    .xPos = midX,
                    .isPress = true,
                    .windowTicks = winTicks,
                    .windowMs = static_cast<float>(winTicks) * msPerTick,
                    .localCps = 0.f,
                    .mode = mode,
                    .speedMult = speedMult,
                    .isTransition = isNearTransition(midX),
                    .strainValue = 0.f
                });
            }
            inCluster = false;
            clusterCount = 0;
        };

        for (size_t i = 0; i < sorted.size(); ++i) {
            auto const* obj = sorted[i];
            advanceToX(obj->x);

            if (obj->category == ObjectCategory::Portal) {
                flushCluster();
                applyPortalMeta(obj->portalType, obj->x);
                continue;
            }

            if (obj->category == ObjectCategory::Orb) {
                flushCluster();
                if (obj->x <= startX) continue;
                float dxPerTick = PhysicsSim::horizontalSpeed(speedMult) * PhysicsSim::DT;
                float orbSpan = std::max(28.f, obj->circleRadius * 2.f * std::max(obj->scaleX, obj->scaleY));
                float rawWin = orbSpan / std::max(0.4f, dxPerTick);
                const float gapY = estimateVerticalGap(i, obj->x, obj->y);

                // Count only corridor-level hazards near the orb vertically (±75 u), ignoring distant deco.
                uint32_t nearbyHazards = 0;
                for (size_t k = i; k > 0 && sorted[k - 1u]->x >= obj->x - 65.f; --k) {
                    auto const* o = sorted[k - 1u];
                    if (o->category == ObjectCategory::Hazard && std::fabs(o->y - obj->y) <= 75.f) {
                        ++nearbyHazards;
                    }
                }
                for (size_t k = i + 1; k < sorted.size() && sorted[k]->x <= obj->x + 65.f; ++k) {
                    auto const* o = sorted[k];
                    if (o->category == ObjectCategory::Hazard && std::fabs(o->y - obj->y) <= 75.f) {
                        ++nearbyHazards;
                    }
                }

                // Wide orb-spam corridors stay forgiving; only narrow precision gaps shrink toward 2-5 ticks.
                if (gapY >= 90.f) {
                    rawWin = std::clamp(rawWin, 9.0f, 18.0f);
                } else if (gapY >= 60.f) {
                    if (nearbyHazards >= 2u && gapY < 80.f) {
                        rawWin = std::min(rawWin * 0.58f, 6.5f);
                    } else {
                        rawWin = std::clamp(rawWin, 6.5f, 14.0f);
                    }
                } else {
                    rawWin = (nearbyHazards >= 2u) ? std::min(rawWin * 0.42f, 3.5f) : std::min(rawWin * 0.60f, 5.0f);
                }

                uint16_t winTicks = static_cast<uint16_t>(std::clamp(std::lround(rawWin), 2l, 18l));
                actions.push_back(ActionWindow{
                    .tick = static_cast<uint32_t>(std::max(0.0, estTickD)),
                    .xPos = obj->x,
                    .isPress = true,
                    .windowTicks = winTicks,
                    .windowMs = static_cast<float>(winTicks) * msPerTick,
                    .localCps = 0.f,
                    .mode = mode,
                    .speedMult = speedMult,
                    .isTransition = isNearTransition(obj->x),
                    .strainValue = 0.f
                });
                continue;
            }

            if (obj->category == ObjectCategory::Hazard) {
                if (!inCluster) {
                    inCluster = true;
                    clusterStartX = obj->x;
                    clusterEndX = obj->x;
                    clusterSumY = obj->y;
                    clusterCount = 1;
                    clusterRefIdx = i;
                } else if (obj->x - clusterEndX <= 75.f) {
                    clusterEndX = obj->x;
                    clusterSumY += obj->y;
                    ++clusterCount;
                } else {
                    flushCluster();
                    inCluster = true;
                    clusterStartX = obj->x;
                    clusterEndX = obj->x;
                    clusterSumY = obj->y;
                    clusterCount = 1;
                    clusterRefIdx = i;
                }
            }
        }
        flushCluster();

        // Deduplicate synthesized fallback actions closer than 18 ticks (~13.3 CPS spacing) so
        // overlapping deco hazards + orbs at near-identical X don't invent phantom micro-taps.
        if (actions.size() > 1) {
            std::sort(actions.begin(), actions.end(), [](ActionWindow const& a, ActionWindow const& b) {
                return a.tick < b.tick;
            });
            std::vector<ActionWindow> deduped;
            deduped.reserve(actions.size());
            for (auto const& a : actions) {
                if (!deduped.empty() && a.tick >= deduped.back().tick && (a.tick - deduped.back().tick) < 18u) {
                    if (a.windowTicks < deduped.back().windowTicks) {
                        deduped.back().windowTicks = a.windowTicks;
                        deduped.back().windowMs = a.windowMs;
                    }
                    deduped.back().isTransition = deduped.back().isTransition || a.isTransition;
                } else {
                    deduped.push_back(a);
                }
            }
            actions = std::move(deduped);
        }

        // Compute informational local CPS (presses per 1.0s centered window, no 0.5s doubling).
        uint16_t tightest = std::numeric_limits<uint16_t>::max();
        for (size_t i = 0; i < actions.size(); ++i) {
            const uint32_t t0 = actions[i].tick;
            uint32_t c1s = 0;
            for (auto const& other : actions) {
                if (!other.isPress) continue;
                uint32_t d = (other.tick > t0) ? (other.tick - t0) : (t0 - other.tick);
                if (d <= 120u) ++c1s;
            }
            float cps = static_cast<float>(c1s);
            actions[i].localCps = cps;
            result.peakCps = std::max(result.peakCps, cps);
            tightest = std::min(tightest, actions[i].windowTicks);
        }

        result.tightestWindowTicks = (tightest == std::numeric_limits<uint16_t>::max()) ? 0 : tightest;
        result.actions = std::move(actions);
        return result;
    }

    WindowAnalysisResult WindowAnalyzer::analyzeEditedInputsFallback(
        LevelData const& level,
        std::vector<TickInput> const& inputs,
        float startX
    ) const {
        WindowAnalysisResult result;
        result.baselineSurvived = false;
        if (inputs.empty()) {
            return result;
        }

        // Collect sorted portals and interactive hazards/orbs for X-to-corridor mapping.
        std::vector<LevelObject const*> sorted;
        sorted.reserve(level.objects.size());
        for (auto const& obj : level.objects) {
            if (obj.category == ObjectCategory::Portal ||
                obj.category == ObjectCategory::Orb ||
                obj.category == ObjectCategory::Hazard ||
                obj.category == ObjectCategory::Solid) {
                sorted.push_back(&obj);
            }
        }
        std::sort(sorted.begin(), sorted.end(), [](LevelObject const* a, LevelObject const* b) {
            return a->x < b->x;
        });

        PlayerMode mode = level.header.startMode;
        float speedMult = level.header.startSpeedMult;
        bool isMini = level.header.startMini;
        float lastTransitionX = -10000.f;
        float curX = 0.f;
        uint32_t curTick = 0;
        size_t portalCursor = 0;

        auto advancePortalsUpTo = [&](float targetX) {
            while (portalCursor < sorted.size() && sorted[portalCursor]->x <= targetX) {
                auto const* o = sorted[portalCursor++];
                if (o->category != ObjectCategory::Portal) continue;
                bool changed = false;
                switch (o->portalType) {
                    case PortalType::Cube:   mode = PlayerMode::Cube; changed = true; break;
                    case PortalType::Ship:   mode = PlayerMode::Ship; changed = true; break;
                    case PortalType::Ball:   mode = PlayerMode::Ball; changed = true; break;
                    case PortalType::UFO:    mode = PlayerMode::UFO; changed = true; break;
                    case PortalType::Wave:   mode = PlayerMode::Wave; changed = true; break;
                    case PortalType::Robot:  mode = PlayerMode::Robot; changed = true; break;
                    case PortalType::Spider: mode = PlayerMode::Spider; changed = true; break;
                    case PortalType::Swing:  mode = PlayerMode::Swing; changed = true; break;
                    case PortalType::Mini:       isMini = true; changed = true; break;
                    case PortalType::NormalSize: isMini = false; changed = true; break;
                    case PortalType::Speed05x: speedMult = 0.5f; changed = true; break;
                    case PortalType::Speed1x:  speedMult = 1.0f; changed = true; break;
                    case PortalType::Speed2x:  speedMult = 2.0f; changed = true; break;
                    case PortalType::Speed3x:  speedMult = 3.0f; changed = true; break;
                    case PortalType::Speed4x:  speedMult = 4.0f; changed = true; break;
                    default: break;
                }
                if (changed) lastTransitionX = o->x;
            }
        };

        const float msPerTick = static_cast<float>(1000.0 / PHYSICS_TPS);
        uint16_t tightest = std::numeric_limits<uint16_t>::max();
        result.actions.reserve(inputs.size());

        for (size_t i = 0; i < inputs.size(); ++i) {
            auto const& inp = inputs[i];
            if (inp.tick > curTick) {
                float speed = std::max(100.f, PhysicsSim::horizontalSpeed(speedMult));
                float dt = static_cast<float>(inp.tick - curTick) / static_cast<float>(PHYSICS_TPS);
                curX += speed * dt;
                curTick = inp.tick;
                advancePortalsUpTo(curX);
            }

            if (curX < startX || inp.isPlayer2 || !inp.isPress) {
                continue;
            }

            // Estimate vertical corridor gap near curX.
            auto it = std::lower_bound(sorted.begin(), sorted.end(), curX - 45.f,
                [](LevelObject const* o, float x) { return o->x < x; });
            float bestAbove = 1e9f;
            float bestBelow = -1e9f;
            uint32_t hazardCount = 0;
            float refY = 120.f;
            float ySum = 0.f;
            uint32_t yCount = 0;
            for (auto jt = it; jt != sorted.end() && (*jt)->x <= curX + 45.f; ++jt) {
                if ((*jt)->category == ObjectCategory::Hazard || (*jt)->category == ObjectCategory::Solid) {
                    ySum += (*jt)->y;
                    ++yCount;
                    if ((*jt)->category == ObjectCategory::Hazard) ++hazardCount;
                }
            }
            if (yCount > 0) refY = ySum / static_cast<float>(yCount);
            for (auto jt = it; jt != sorted.end() && (*jt)->x <= curX + 45.f; ++jt) {
                if ((*jt)->category != ObjectCategory::Hazard && (*jt)->category != ObjectCategory::Solid) continue;
                if ((*jt)->y > refY + 12.f) bestAbove = std::min(bestAbove, (*jt)->y);
                else if ((*jt)->y < refY - 12.f) bestBelow = std::max(bestBelow, (*jt)->y);
            }
            float gapY = (bestAbove < 1e8f && bestBelow > -1e8f) ? std::max(18.f, bestAbove - bestBelow) : 140.f;
            float speedFactor = std::clamp(PhysicsSim::horizontalSpeed(speedMult) / 311.58f, 0.8f, 1.9f);

            float winTicksF = 14.f;
            if (gapY < 60.f) {
                winTicksF = 1.8f + 3.2f * std::clamp((gapY - 22.f) / 38.f, 0.f, 1.f);
            } else if (gapY < 95.f) {
                winTicksF = 5.0f + 7.0f * ((gapY - 60.f) / 35.f);
            } else if (hazardCount >= 3u) {
                winTicksF = 6.5f;
            }
            if (isMini) winTicksF *= 0.90f;
            winTicksF /= std::pow(speedFactor, 0.35f);

            uint16_t winTicks = static_cast<uint16_t>(std::clamp(std::lround(winTicksF), 1l, 28l));
            float cps = computeLocalCps(inputs, i);
            float speed = std::max(100.f, PhysicsSim::horizontalSpeed(speedMult));
            bool isTrans = std::fabs(curX - lastTransitionX) <= speed * 0.5f;

            result.actions.push_back(ActionWindow{
                .tick = inp.tick,
                .xPos = curX,
                .isPress = true,
                .windowTicks = winTicks,
                .windowMs = static_cast<float>(winTicks) * msPerTick,
                .localCps = cps,
                .mode = mode,
                .speedMult = speedMult,
                .isTransition = isTrans,
                .strainValue = 0.f
            });
            result.peakCps = std::max(result.peakCps, cps);
            tightest = std::min(tightest, winTicks);
        }

        result.tightestWindowTicks = (tightest == std::numeric_limits<uint16_t>::max()) ? 0 : tightest;
        return result;
    }

    WindowAnalysisResult WindowAnalyzer::mergeHybridAnalysis(
        WindowAnalysisResult exact,
        WindowAnalysisResult fallback,
        float splitX
    ) {
        WindowAnalysisResult merged;
        merged.baselineSurvived = exact.baselineSurvived;
        merged.cancelled = exact.cancelled || fallback.cancelled;

        merged.actions.reserve(exact.actions.size() + fallback.actions.size());
        for (auto& a : exact.actions) {
            if (a.xPos <= splitX) {
                merged.actions.push_back(std::move(a));
            }
        }
        for (auto& a : fallback.actions) {
            if (a.xPos > splitX) {
                merged.actions.push_back(std::move(a));
            }
        }

        std::sort(merged.actions.begin(), merged.actions.end(), [](ActionWindow const& a, ActionWindow const& b) {
            return a.tick < b.tick;
        });

        uint16_t tightest = std::numeric_limits<uint16_t>::max();
        for (auto const& a : merged.actions) {
            merged.peakCps = std::max(merged.peakCps, a.localCps);
            if (a.windowTicks > 0) {
                tightest = std::min(tightest, a.windowTicks);
            }
        }
        merged.tightestWindowTicks = (tightest == std::numeric_limits<uint16_t>::max()) ? 0 : tightest;
        return merged;
    }

} // namespace gdpp::core
