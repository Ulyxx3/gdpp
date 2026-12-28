#pragma once

#include "LevelData.hpp"
#include "Types.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>

namespace gdpp::core {

    struct WindowAnalyzerConfig {
        uint16_t maxPerturbTicks = 48;       // ±200 ms search bound at 240 TPS
        uint32_t lookaheadTicks = 240;       // 1.0 s survival horizon per perturbation
        uint32_t checkpointStrideTicks = 16; // Snapshot every ~66 ms
    };

    struct WindowAnalysisResult {
        bool baselineSurvived = true;
        bool cancelled = false;
        std::vector<ActionWindow> actions;
        float peakCps = 0.f;
        uint16_t tightestWindowTicks = 0;
    };

    /// @brief Perturbs each press/release timing forward & backward at 240 TPS to measure exact frame windows.
    class WindowAnalyzer {
    public:
        explicit WindowAnalyzer(WindowAnalyzerConfig config = {}) : m_config(std::move(config)) {}

        [[nodiscard]] WindowAnalysisResult analyze(
            LevelData const& level,
            std::vector<TickInput> const& inputs,
            std::function<void(float progress01)> const& onProgress = nullptr,
            std::atomic<bool> const* cancelFlag = nullptr
        ) const;

    private:
        WindowAnalyzerConfig m_config;
    };

} // namespace gdpp::core
