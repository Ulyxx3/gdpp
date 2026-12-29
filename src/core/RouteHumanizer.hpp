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

    /// @brief Concrete human action primitives evaluated by the `ShowTrajectory`-powered
    /// predictive lookahead solver.
    enum class LookaheadActionKind : uint8_t {
        Coast,
        Hold,
        Release,
        TapNow,
        DelayedClick,
        OrbTap,
        DashHold,
        RobotHold
    };

    struct LookaheadCandidateMetrics {
        LookaheadActionKind kind = LookaheadActionKind::Coast;
        uint32_t survivedTicks = 0;
        uint32_t horizonTicks = 160;
        float startX = 0.f;
        float maxX = 0.f;
        float minRedClearance = 0.f;
        bool changesHoldState = false;
        uint16_t holdDurationTicks = 0;
        float localCps = 0.f;
        bool survivedFullHorizon = false;
    };

    struct LookaheadDecision {
        size_t bestIndex = 0;
        float bestScore = -1e9f;
        bool allOptionsDieSoon = false;
    };

    /// @brief Scores a predicted future trajectory favoring full survival, hazard clearance,
    /// and minimal human-viable clicks (strong bonus for coasting when safe).
    [[nodiscard]] float scoreLookaheadCandidate(LookaheadCandidateMetrics const& m) noexcept;

    /// @brief Selects the best lookahead candidate and flags `allOptionsDieSoon` when every
    /// candidate dies before `dangerThresholdTicks` (signaling checkpoint backtracking).
    [[nodiscard]] LookaheadDecision selectBestLookaheadOption(
        std::vector<LookaheadCandidateMetrics> const& options,
        uint32_t dangerThresholdTicks = 28
    ) noexcept;

} // namespace gdpp::core
