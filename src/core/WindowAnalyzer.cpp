#include "WindowAnalyzer.hpp"
#include "PhysicsSim.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace gdpp::core {

    namespace {

        bool simulatePerturbed(
            LevelData const& level,
            SimState state,
            std::vector<TickInput> const& inputs,
            size_t actionIdx,
            uint32_t perturbedTick,
            uint32_t horizonEndTick
        ) {
            // Find first input at or after state.tick.
            size_t idx = 0;
            bool holding = state.wasHolding;
            while (idx < inputs.size()) {
                uint32_t effTick = (idx == actionIdx) ? perturbedTick : inputs[idx].tick;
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
                    uint32_t effTick = (idx == actionIdx) ? perturbedTick : inputs[idx].tick;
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

            auto countPressesInHalfWindow = [&](uint32_t halfWindowTicks) noexcept {
                uint32_t presses = 0;
                for (auto const& inp : inputs) {
                    if (inp.isPlayer2 || !inp.isPress) continue;
                    uint32_t diff = (inp.tick > centerTick) ? (inp.tick - centerTick) : (centerTick - inp.tick);
                    if (diff <= halfWindowTicks) {
                        ++presses;
                    }
                }
                double windowSec = (static_cast<double>(halfWindowTicks) * 2.0) / PHYSICS_TPS;
                return static_cast<float>(static_cast<double>(presses) / std::max(0.05, windowSec));
            };

            // Max of 1.0s centered window (±120 ticks) and 0.5s burst window (±60 ticks).
            return std::max(countPressesInHalfWindow(120u), countPressesInHalfWindow(60u));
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
        actions.resize(inputs.size());

        for (uint32_t t = 0; t < maxTicks; ++t) {
            while (inputIdx < inputs.size() && inputs[inputIdx].tick <= state.tick) {
                if (!actionRecorded[inputIdx]) {
                    actionRecorded[inputIdx] = true;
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
            int32_t maxEarly = static_cast<int32_t>(std::min<uint32_t>(m_config.maxPerturbTicks, origTick));
            int32_t maxLate = static_cast<int32_t>(m_config.maxPerturbTicks);

            // Prevent swapping ordering across adjacent same-player inputs.
            if (i > 0 && !inputs[i - 1].isPlayer2) {
                int32_t gap = static_cast<int32_t>(origTick) - static_cast<int32_t>(inputs[i - 1].tick) - 1;
                maxEarly = std::min(maxEarly, std::max(0, gap));
            }
            if (i + 1 < inputs.size() && !inputs[i + 1].isPlayer2) {
                int32_t gap = static_cast<int32_t>(inputs[i + 1].tick) - static_cast<int32_t>(origTick) - 1;
                maxLate = std::min(maxLate, std::max(0, gap));
            }

            const uint32_t rewindTarget = (origTick > static_cast<uint32_t>(maxEarly))
                ? (origTick - static_cast<uint32_t>(maxEarly))
                : 0u;
            size_t cpIdx = std::min<size_t>(rewindTarget / stride, checkpoints.size() - 1u);
            const SimState& cp = checkpoints[cpIdx];
            const uint32_t horizonEnd = origTick + m_config.lookaheadTicks;

            int32_t minSafe = 0;
            for (int32_t d = 1; d <= maxEarly; ++d) {
                uint32_t pTick = origTick - static_cast<uint32_t>(d);
                if (simulatePerturbed(level, cp, inputs, i, pTick, horizonEnd)) {
                    minSafe = -d;
                } else {
                    break;
                }
            }

            int32_t maxSafe = 0;
            for (int32_t d = 1; d <= maxLate; ++d) {
                uint32_t pTick = origTick + static_cast<uint32_t>(d);
                if (simulatePerturbed(level, cp, inputs, i, pTick, horizonEnd)) {
                    maxSafe = d;
                } else {
                    break;
                }
            }

            aw.windowTicks = static_cast<uint16_t>(std::max(1, maxSafe - minSafe + 1));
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

} // namespace gdpp::core
