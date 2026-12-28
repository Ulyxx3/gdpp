#pragma once

#include "LevelData.hpp"
#include "Types.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace gdpp::core {

    using ProgressCallback = std::function<void(float progress01)>;

    /// @brief Sorts inputs and removes invalid release-before-press and duplicate state entries.
    [[nodiscard]] std::vector<TickInput> sanitizeTickInputs(std::vector<TickInput> inputs);

    struct HumanConstraints {
        float maxSustainedCps = 12.0f;  // Over 0.5s window (120 ticks)
        float maxBurstCps = 16.0f;      // Over 0.15s window (36 ticks)
        uint16_t minHoldTicks = 8;      // ~33 ms at 240 TPS
        uint16_t minReleaseTicks = 8;   // ~33 ms at 240 TPS
    };

    struct SolverConfig {
        size_t beamWidth = 96;
        uint32_t fineStepTicks = 3;
        uint32_t coarseStepTicks = 6;
        uint32_t maxNodeExpansions = 120000;
        double timeBudgetSec = 10.0;
        HumanConstraints human;
    };

    struct PathResult {
        bool solved = false;
        bool cancelled = false;
        bool usedMacroFallback = false;
        bool inhumanFlag = false;
        float progressReached = 0.f; // 0.0 - 1.0
        uint32_t nodesExpanded = 0;
        std::string confidence = "none"; // "high", "medium", "partial", "macro", "failed"
        std::string error;
        std::vector<TickInput> inputs;
    };

    /// @brief Common interface for autonomous solvers and macro/replay fallbacks.
    class IPathProvider {
    public:
        virtual ~IPathProvider() = default;
        [[nodiscard]] virtual PathResult computePath(
            LevelData const& level,
            ProgressCallback const& onProgress = nullptr,
            std::atomic<bool> const* cancelFlag = nullptr
        ) = 0;
    };

    /// @brief Thread-safe, cancellable, human-constrained Beam Search solver over 240 TPS GD 2.2 physics.
    class BeamSearchSolver final : public IPathProvider {
    public:
        explicit BeamSearchSolver(SolverConfig config = {}) : m_config(std::move(config)) {}

        [[nodiscard]] PathResult computePath(
            LevelData const& level,
            ProgressCallback const& onProgress = nullptr,
            std::atomic<bool> const* cancelFlag = nullptr
        ) override;

        [[nodiscard]] SolverConfig const& config() const noexcept { return m_config; }

    private:
        SolverConfig m_config;
    };

    /// @brief Macro/replay fallback provider supporting `.gdr`/`.gdr2` JSON, NaNDL `.json`/`.fwc`, or raw inputs.
    class ReplayPathProvider final : public IPathProvider {
    public:
        explicit ReplayPathProvider(std::vector<TickInput> inputs = {})
            : m_inputs(std::move(inputs)) {}

        [[nodiscard]] static ReplayPathProvider fromGdrJson(std::string_view jsonText, std::string* errorOut = nullptr);
        [[nodiscard]] static ReplayPathProvider fromNandlOrFwcJson(std::string_view jsonText, std::string* errorOut = nullptr);

        /// @brief Serializes a tick-input sequence to standard GDR JSON for export / inspection in GD/Eclipse.
        [[nodiscard]] static std::string toGdrJson(
            std::vector<TickInput> const& inputs,
            std::string_view levelName = "",
            int32_t levelId = 0,
            double framerate = PHYSICS_TPS
        );

        [[nodiscard]] bool valid() const noexcept { return m_parseOk; }
        [[nodiscard]] std::vector<TickInput> const& inputs() const noexcept { return m_inputs; }

        [[nodiscard]] PathResult computePath(
            LevelData const& level,
            ProgressCallback const& onProgress = nullptr,
            std::atomic<bool> const* cancelFlag = nullptr
        ) override;

    private:
        std::vector<TickInput> m_inputs;
        bool m_parseOk = true;
        std::string m_parseError;
    };

} // namespace gdpp::core
