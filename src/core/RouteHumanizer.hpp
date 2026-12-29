#pragma once

#include "Types.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>

namespace gdpp::core {

    /// @brief Weights governing human-intended route scoring during search & post-solve evaluation.
    struct HumanScoreParams {
        float progressWeight = 1.0f;
        float clearanceBonusPerUnit = 2.4f;
        float maxClearanceRewarded = 45.f;
        float clickPenalty = 28.0f;
        float microTapPenalty = 90.0f;      // Heavy penalty for holds/releases < 8 ticks (~33ms)
        float highCpsPenaltyPerCps = 22.0f; // Penalty above comfortableCps
        float comfortableCps = 7.5f;
    };

    /// @brief Computes a heuristic score favoring clean, centered, low-click human routes.
    [[nodiscard]] float computeHumanRouteScore(
        float progressX,
        float minClearance,
        uint32_t totalClicks,
        uint32_t microTapCount,
        float localCps,
        HumanScoreParams const& params = {}
    ) noexcept;

    /// @brief Callback testing whether `candidate` survives starting from `fromTick`.
    using SurvivalCheckFn = std::function<bool(std::vector<TickInput> const& candidate, uint32_t fromTick)>;

    /// @brief Removes redundant/non-essential press+release pairs (and merges `< 6t` micro-chatter)
    /// whenever dropping them still passes `survivesFrom`.
    [[nodiscard]] std::vector<TickInput> pruneRedundantInputs(
        std::vector<TickInput> inputs,
        SurvivalCheckFn const& survivesFrom,
        std::atomic<bool> const* cancelFlag = nullptr
    );

    struct CenteredWindowResult {
        std::vector<TickInput> inputs;
        std::vector<ActionWindow> actions;
    };

    /// @brief Measures `[earlyMargin, lateMargin]` survival windows for each input using
    /// `survivesFrom` (via step + binary refinement), and shifts skewed clicks toward the
    /// center of their safe window when downstream survival holds.
    [[nodiscard]] CenteredWindowResult centerInputWindows(
        std::vector<TickInput> inputs,
        std::vector<ActionWindow> baseActions,
        SurvivalCheckFn const& survivesFrom,
        uint16_t maxPerturbTicks = 48,
        std::atomic<bool> const* cancelFlag = nullptr
    );

} // namespace gdpp::core
