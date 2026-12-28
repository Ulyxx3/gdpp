#pragma once

#include "Types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace gdpp::core {

    struct StrainConfig {
        uint32_t numBuckets = 100;
        double strainDecayBase = 0.06;     // Fast decay so forgiving clicks cannot snowball
        float humanSigmaMs = 18.0f;        // Std-dev (ms) for erf timing pass-probability kernel
        float spamCpsThreshold = 999.0f;   // Disabled in gap-only mode (CPS kept informational)
        float chokeSigmaThreshold = 1.25f; // Std-devs above mean for choke-point tagging
        uint32_t maxChokePoints = 12;
        float sectionWeightExponent = 1.65f;
        float chokeWeightBoost = 1.35f;
    };

    struct StrainProfileMeta {
        int32_t levelId = 0;
        int32_t levelVersion = 0;
        int32_t starsCount = 0;
        float levelLengthX = 0.f;
        bool usedMacroFallback = false;
        bool inhumanFlag = false;
        std::string solverConfidence = "high";
        std::vector<TickInput> sourceInputs;
    };

    /// @brief osu! ppv2-inspired strain decay, choke-point/spam tagger, Star Rating & Max PP engine.
    /// Pure C++23 with zero Geode/Cocos dependencies.
    class StrainEngine {
    public:
        explicit StrainEngine(StrainConfig config = {}) : m_config(std::move(config)) {}

        /// @brief Computes raw per-action difficulty strain injection (before exponential decay).
        [[nodiscard]] float computeActionInjection(ActionWindow const& action) const noexcept;

        /// @brief Builds a complete, normalized `LevelDifficultyProfile` from `WindowAnalyzer` output.
        [[nodiscard]] LevelDifficultyProfile computeProfile(
            std::vector<ActionWindow> actions,
            StrainProfileMeta const& meta
        ) const;

        [[nodiscard]] StrainConfig const& config() const noexcept { return m_config; }

    private:
        StrainConfig m_config;
    };

} // namespace gdpp::core
