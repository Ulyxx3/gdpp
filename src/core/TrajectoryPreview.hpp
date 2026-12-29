#pragma once

#include "LevelData.hpp"
#include "Types.hpp"

#include <cstdint>
#include <vector>

namespace gdpp::core {

    struct PreviewTrajectoryResult {
        std::vector<TrajectorySample> samples;
        bool died = false;
        uint32_t deathTick = 0;
        float deathX = 0.f;
        float deathY = 0.f;
        int32_t killedByObjectId = -1;
    };

    /// @brief Instantly simulates forward from `editTick` against `level` and optional
    /// real-engine `snapshot` hitboxes so Visual Editor edits redraw in < 2ms.
    [[nodiscard]] PreviewTrajectoryResult simulatePreviewFromEdit(
        LevelData const& level,
        LevelVisualSnapshot const* snapshot,
        std::vector<TickInput> const& editedInputs,
        uint32_t editTick,
        uint32_t horizonTicks = 1200
    );

    /// @brief Builds a fallback `LevelVisualSnapshot` directly from `LevelData` + `PhysicsSim`
    /// when a level has not yet been scanned in-engine.
    [[nodiscard]] LevelVisualSnapshot buildVisualSnapshotFromLevelData(
        LevelData const& level,
        std::vector<TickInput> const& inputs,
        int32_t levelId,
        int32_t levelVersion,
        uint32_t maxTicks = 0
    );

} // namespace gdpp::core
