#pragma once

#include "LevelData.hpp"
#include "Types.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace gdpp::core {

    /// @brief Fixed-size, trivially copyable GD 2.2 (240 TPS) player simulation state.
    /// Zero heap allocations so BeamSearchSolver and WindowAnalyzer can clone thousands of states fast.
    struct SimState {
        static constexpr size_t USED_RING_SIZE = 24;

        uint32_t tick = 0;
        double timeSec = 0.0;

        float x = 0.f;
        float y = 15.f;      // Center Y; ground surface is y = 0.f (normal player center = 15.f).
        float vy = 0.f;      // Vertical velocity in GD 60Hz-step units (sign relative to world Y up).
        float speedMult = 1.0f;
        float modeMinY = 0.f;
        float modeMaxY = 100000.f;

        PlayerMode mode = PlayerMode::Cube;
        bool isUpsideDown = false;
        bool isMini = false;
        bool isOnGround = true;
        bool isDead = false;
        bool isDashing = false;
        int8_t dashDir = 0;  // +1 green dash (up), -1 flipped, 0 straight/none

        bool wasHolding = false;
        bool jumpBuffered = false;
        uint16_t robotHoldTicks = 0;
        uint16_t holdTicks = 0;
        uint16_t releaseTicks = 240;

        uint8_t usedHead = 0;
        uint8_t usedCount = 0;
        std::array<uint32_t, USED_RING_SIZE> usedObjects{};

        [[nodiscard]] bool hasUsedObject(uint32_t idx) const noexcept {
            for (uint8_t i = 0; i < usedCount; ++i) {
                if (usedObjects[i] == idx) {
                    return true;
                }
            }
            return false;
        }

        void markObjectUsed(uint32_t idx) noexcept {
            if (hasUsedObject(idx)) {
                return;
            }
            usedObjects[usedHead] = idx;
            usedHead = static_cast<uint8_t>((usedHead + 1u) % USED_RING_SIZE);
            if (usedCount < USED_RING_SIZE) {
                ++usedCount;
            }
        }
    };

    struct PathSimSummary {
        bool survived = true;
        bool reachedGoal = false;
        uint32_t ticksSimulated = 0;
        uint32_t deathTick = 0;
        float maxX = 0.f;
        int32_t killedByObjectId = -1;
    };

    /// @brief Standalone GD 2.2 (240 TPS) physics & Yellow/Red/Blue collision simulator.
    class PhysicsSim {
    public:
        static constexpr float STEP = static_cast<float>(60.0 / PHYSICS_TPS); // 0.25
        static constexpr float DT = static_cast<float>(1.0 / PHYSICS_TPS);
        static constexpr float GROUND_Y = 0.f;
        static constexpr float OUTER_SIZE_NORMAL = 30.f;
        static constexpr float OUTER_SIZE_MINI = 18.f;
        static constexpr float WAVE_SIZE_NORMAL = 10.f;
        static constexpr float WAVE_SIZE_MINI = 6.f;
        static constexpr float INNER_RATIO = 0.3f; // Matches ShowHitboxes.cpp: getObjectRect(0.3f, 0.3f)

        // Exact GD 2.2 horizontal velocities in world units/sec.
        [[nodiscard]] static float horizontalSpeed(float speedMult) noexcept;

        /// @brief Computes player outer AABB (blue landable/surface box).
        [[nodiscard]] static AABB outerHitbox(SimState const& state) noexcept;

        /// @brief Computes player inner center AABB (yellow 0.3x0.3 death box).
        [[nodiscard]] static AABB innerHitbox(SimState const& state) noexcept;

        /// @brief Initializes a starting state from `level.header`.
        [[nodiscard]] static SimState makeInitialState(LevelData const& level) noexcept;

        /// @brief Advances simulation by exactly one 240 TPS tick.
        static void step(SimState& state, LevelData const& level, bool holdButton) noexcept;

        /// @brief Computes shortest distance from player hitbox to nearby red hazard edges (used for centering).
        [[nodiscard]] static float minHazardClearance(SimState const& state, LevelData const& level) noexcept;

        /// @brief Returns true if an interactive orb/pad/portal lies near `[minX, maxX]`.
        [[nodiscard]] static bool hasUpcomingInteractive(
            LevelData const& level,
            float minX,
            float maxX
        ) noexcept;

        /// @brief Simulates a sequence of tick-indexed inputs across the level.
        [[nodiscard]] static PathSimSummary simulatePath(
            LevelData const& level,
            std::vector<TickInput> const& inputs,
            uint32_t maxTicks = 0
        );
    };

} // namespace gdpp::core
