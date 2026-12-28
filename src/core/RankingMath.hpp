#pragma once

#include "Types.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gdpp::core {

    constexpr double PP_WEIGHT_DECAY = 0.95;
    constexpr float MAX_CALIBRATED_PP = 1300.f;

    struct ScoreSubmissionPayload {
        int32_t levelId = 0;
        int32_t levelVersion = 0;
        std::string levelName;
        float earnedPP = 0.f;
        float maxPP = 0.f;
        uint32_t cleanChokes = 0;
        uint32_t totalChokes = 0;
        float noclipMisses = 0.f;
        float progressPct = 0.f;
        bool isRankedEligible = false;
        bool isRated = true;
        int32_t starsCount = 10;
    };

    struct ScoreValidationResult {
        bool valid = true;
        std::string error;
    };

    /// @brief Computes osu!-style weighted contribution `rawPP * 0.95^rankIndex`.
    [[nodiscard]] float computeWeightedContribution(float rawPP, size_t rankIndex) noexcept;

    /// @brief Sorts PP scores descending and computes `sum(p_k * 0.95^k)`.
    [[nodiscard]] float computeWeightedTotalPP(std::vector<float> scores);

    /// @brief Keeps only the highest `earnedPP` per `levelId`, sorts descending, and fills `weightedPP`.
    [[nodiscard]] std::vector<PlayerPPScore> deduplicateBestPerLevel(
        std::vector<PlayerPPScore> const& scores
    );

    /// @brief Sorts profiles by `totalPP DESC, bestPlayPP DESC, accountId ASC` and assigns SQL `RANK()`.
    void sortAndRankGlobalLeaderboard(std::vector<PlayerProfile>& profiles);

    /// @brief Validates score bounds matching the Supabase Edge Function anti-tamper rules.
    [[nodiscard]] ScoreValidationResult validateScorePayload(ScoreSubmissionPayload const& payload);

} // namespace gdpp::core
