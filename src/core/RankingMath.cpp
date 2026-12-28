#include "RankingMath.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace gdpp::core {

    namespace {
        [[nodiscard]] float sanitizeNonNeg(float v) noexcept {
            return (std::isfinite(v) && v > 0.f) ? v : 0.f;
        }
    } // namespace

    float computeWeightedContribution(float rawPP, size_t rankIndex) noexcept {
        double val = static_cast<double>(sanitizeNonNeg(rawPP))
            * std::pow(PP_WEIGHT_DECAY, static_cast<double>(rankIndex));
        return std::isfinite(val) ? static_cast<float>(val) : 0.f;
    }

    float computeWeightedTotalPP(std::vector<float> scores) {
        if (scores.empty()) {
            return 0.f;
        }
        for (float& s : scores) {
            s = sanitizeNonNeg(s);
        }
        std::sort(scores.begin(), scores.end(), std::greater<float>());

        double total = 0.0;
        double weight = 1.0;
        for (float s : scores) {
            total += static_cast<double>(s) * weight;
            weight *= PP_WEIGHT_DECAY;
        }
        return std::isfinite(total) ? static_cast<float>(total) : 0.f;
    }

    std::vector<PlayerPPScore> deduplicateBestPerLevel(std::vector<PlayerPPScore> const& scores) {
        std::unordered_map<int32_t, PlayerPPScore> bestByLevel;
        bestByLevel.reserve(scores.size());

        for (auto const& s : scores) {
            float cleanPP = sanitizeNonNeg(s.earnedPP);
            auto it = bestByLevel.find(s.levelId);
            if (it == bestByLevel.end() || cleanPP > sanitizeNonNeg(it->second.earnedPP)) {
                PlayerPPScore copy = s;
                copy.earnedPP = cleanPP;
                bestByLevel[s.levelId] = std::move(copy);
            }
        }

        std::vector<PlayerPPScore> out;
        out.reserve(bestByLevel.size());
        for (auto& kv : bestByLevel) {
            out.push_back(std::move(kv.second));
        }

        std::sort(out.begin(), out.end(), [](PlayerPPScore const& a, PlayerPPScore const& b) {
            if (a.earnedPP != b.earnedPP) return a.earnedPP > b.earnedPP;
            return a.levelId < b.levelId;
        });

        for (size_t i = 0; i < out.size(); ++i) {
            out[i].weightedPP = computeWeightedContribution(out[i].earnedPP, i);
        }
        return out;
    }

    void sortAndRankGlobalLeaderboard(std::vector<PlayerProfile>& profiles) {
        std::sort(profiles.begin(), profiles.end(), [](PlayerProfile const& a, PlayerProfile const& b) {
            float ta = sanitizeNonNeg(a.totalPP);
            float tb = sanitizeNonNeg(b.totalPP);
            if (ta != tb) return ta > tb;

            float ba = sanitizeNonNeg(a.bestPlayPP);
            float bb = sanitizeNonNeg(b.bestPlayPP);
            if (ba != bb) return ba > bb;

            return a.accountId < b.accountId;
        });

        for (size_t i = 0; i < profiles.size(); ++i) {
            if (i > 0 &&
                sanitizeNonNeg(profiles[i].totalPP) == sanitizeNonNeg(profiles[i - 1].totalPP) &&
                sanitizeNonNeg(profiles[i].bestPlayPP) == sanitizeNonNeg(profiles[i - 1].bestPlayPP)) {
                profiles[i].globalRank = profiles[i - 1].globalRank;
            } else {
                profiles[i].globalRank = static_cast<int32_t>(i + 1u);
            }
        }
    }

    ScoreValidationResult validateScorePayload(ScoreSubmissionPayload const& payload) {
        if (!payload.isRated || payload.starsCount <= 0) {
            return {false, "Unrated levels are not eligible for ranked PP"};
        }
        if (!payload.isRankedEligible) {
            return {false, "Run is not RankedEligible"};
        }
        if (payload.levelId <= 0 || payload.levelVersion < 0) {
            return {false, "Invalid level ID or version"};
        }
        if (!std::isfinite(payload.earnedPP) || payload.earnedPP < 0.f || payload.earnedPP > MAX_CALIBRATED_PP) {
            return {false, "Invalid earned PP value"};
        }
        if (!std::isfinite(payload.maxPP) || payload.maxPP < 0.f || payload.maxPP > MAX_CALIBRATED_PP) {
            return {false, "Invalid max PP bound"};
        }
        if (payload.earnedPP > payload.maxPP + 0.5f) {
            return {false, "Earned PP exceeds level max PP"};
        }
        if (!std::isfinite(payload.progressPct) || payload.progressPct < 0.f || payload.progressPct > 100.f) {
            return {false, "Progress percentage out of bounds"};
        }
        if (payload.cleanChokes > payload.totalChokes) {
            return {false, "Clean chokes cannot exceed total chokes"};
        }
        if (!std::isfinite(payload.noclipMisses) || payload.noclipMisses < 0.f) {
            return {false, "Invalid noclip miss count"};
        }
        return {true, {}};
    }

} // namespace gdpp::core
