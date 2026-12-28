#pragma once

#include "PPEngine.hpp"
#include "Types.hpp"

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace gdpp::core {

    /// @brief Tracks Safe-Noclip PP Mode session lifecycle, collision rising-edges, and run integrity.
    /// Pure C++23 with no Geode/Cocos dependencies so it can be unit tested natively.
    class SessionManager {
    public:
        static SessionManager& get();

        SessionManager() = default;

        /// @brief Arms PP Mode for the next PlayLayer::init matching `levelId`.
        void armForLevel(int32_t levelId, int32_t levelVersion, std::string levelName = {}, int32_t starsCount = 0);

        /// @brief Arms Autoplay (Watch Bot) mode with Safe Mode enforced and 0 PP.
        void armForAutoplay(
            int32_t levelId,
            int32_t levelVersion,
            std::string levelName,
            std::vector<TickInput> replayInputs
        );

        /// @brief Arms Practice-Fix Bot Recorder mode with Safe Mode enforced and 0 PP.
        void armForRecordBot(
            int32_t levelId,
            int32_t levelVersion,
            std::string levelName,
            int32_t starsCount = 0
        );

        /// @brief Clears any armed request without affecting an active session.
        void disarm();

        /// @brief Returns true if PP Mode was armed for `levelId`.
        [[nodiscard]] bool isArmedForLevel(int32_t levelId) const noexcept;

        /// @brief Caches a computed or fetched difficulty profile keyed by `(levelId, levelVersion)`.
        void cacheProfile(LevelDifficultyProfile profile);

        /// @brief Retrieves a cached difficulty profile if present.
        [[nodiscard]] std::optional<LevelDifficultyProfile> getCachedProfile(
            int32_t levelId,
            int32_t levelVersion
        ) const;

        /// @brief Starts an active Safe-Noclip PP session for the given level.
        void beginSession(
            int32_t levelId,
            int32_t levelVersion,
            std::optional<LevelDifficultyProfile> profile = std::nullopt,
            std::optional<int32_t> starsCountOverride = std::nullopt
        );

        /// @brief Resets per-attempt counters and rising-edge tracking while keeping Safe Mode enforced.
        void resetAttempt(RunIntegrityStatus integrity = {});

        /// @brief Records a suppressed `destroyPlayer` collision during the current physics tick.
        void onNoclipCollision(
            float playerX,
            uint32_t rawHalfTickProgress,
            int32_t objectId = -1,
            uintptr_t obstacleKey = 0
        );

        /// @brief Advances collision/progress tracking once per physics tick (mirrors eclipse_ulyx Noclip).
        void onPhysicsTick(float playerX, float progressPct, uint32_t rawHalfTickProgress);

        /// @brief Flags the current attempt as unranked with a human-readable violation reason.
        void markUnranked(std::string reason);

        /// @brief Finalizes the active run on level completion and returns a state snapshot.
        LivePPRunState completeRun();

        /// @brief Drains queued PP HUD events (clean chokes, misses, approaching warnings).
        [[nodiscard]] std::vector<PPEvent> drainEvents();

        /// @brief Tears down the active PP session and disarms any pending launch.
        void endSession();

        /// @brief Returns all pending autoplay inputs up to `rawHalfTickProgress` (480 half-ticks/s).
        [[nodiscard]] std::vector<TickInput> pollAutoplayInputs(uint32_t rawHalfTickProgress);

        /// @brief Seeks autoplay cursor to the first input at or after `frame` (240 TPS).
        void seekAutoplay(uint32_t frame);

        /// @brief Returns whether `isPlayer2`'s button was held at `frame` in the autoplay replay.
        [[nodiscard]] bool isAutoplayButtonDownAt(uint32_t frame, bool isPlayer2) const noexcept;

        /// @brief Returns the highest tick in the active autoplay replay.
        [[nodiscard]] uint32_t autoplayMaxFrame() const noexcept;

        /// @brief Returns the sanitized autoplay input list.
        [[nodiscard]] std::vector<TickInput> const& autoplayInputs() const noexcept {
            return m_autoplayInputs;
        }

        /// @brief Records a single button transition during `SessionMode::RecordBot`.
        void recordBotInput(uint32_t tick, bool isPress, bool isPlayer2);

        /// @brief Rolls back recorded inputs after `checkpointTick` and releases held buttons.
        void rollbackRecordedInputsAfter(uint32_t checkpointTick);

        /// @brief Clears all recorded bot inputs.
        void clearRecordedInputs();

        /// @brief Returns a sanitized copy of the recorded bot inputs.
        [[nodiscard]] std::vector<TickInput> recordedInputs() const;

        [[nodiscard]] bool isActive() const noexcept { return m_state.active; }
        [[nodiscard]] bool isAutoplay() const noexcept { return m_state.active && m_state.mode == SessionMode::Autoplay; }
        [[nodiscard]] bool isRecordingBot() const noexcept { return m_state.active && m_state.mode == SessionMode::RecordBot; }
        [[nodiscard]] bool isSafeModeEnforced() const noexcept { return m_state.active; }
        [[nodiscard]] const LivePPRunState& state() const noexcept { return m_state; }
        [[nodiscard]] const std::string& levelName() const noexcept { return m_levelName; }
        [[nodiscard]] const std::optional<NoclipCollisionEvent>& lastCollision() const noexcept {
            return m_lastCollision;
        }
        [[nodiscard]] const std::optional<LevelDifficultyProfile>& activeProfile() const noexcept {
            return m_profile;
        }

    private:
        void populateSectionsFromProfile();

        bool m_armed = false;
        SessionMode m_armedMode = SessionMode::None;
        int32_t m_armedLevelId = 0;
        int32_t m_armedLevelVersion = 0;
        int32_t m_armedStarsCount = 0;
        bool m_hasArmedStars = false;
        std::string m_levelName;
        std::vector<TickInput> m_armedAutoplayInputs;
        std::vector<TickInput> m_autoplayInputs;
        size_t m_autoplayCursor = 0;
        std::vector<TickInput> m_recordedInputs;

        bool m_wouldDieTick = false;
        bool m_deadLastTick = false;

        std::optional<NoclipCollisionEvent> m_lastCollision;
        std::optional<LevelDifficultyProfile> m_profile;
        mutable std::mutex m_cacheMutex;
        std::unordered_map<uint64_t, LevelDifficultyProfile> m_profileCache;
        PPEngine m_ppEngine;
        LivePPRunState m_state;
    };

} // namespace gdpp::core
