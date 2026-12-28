#pragma once

#include "Types.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace gdpp::core {

    struct PPEngineConfig {
        double missDecayFactor = 0.94;           // osu!-style exponential decay: earnedBasePP * 0.94^effectiveMisses
        float normalMissWeight = 1.0f;
        float chokeMissWeight = 1.25f;
        uint32_t missCooldownTicks = 24;         // ~100 ms deduplication for same obstacle
        uint32_t switchObstacleCooldownTicks = 6;// ~25 ms when transitioning onto a distinct obstacle
        float chokeApproachDistanceX = 260.f;    // ~0.8s lookahead warning before choke point
        float maxNormalTickDeltaX = 180.f;       // StartPos / teleport guard
    };

    /// @brief Section-based live Safe-Noclip PP engine (NOT noclip accuracy).
    /// Separates per-tick section invalidation (anti-cheese) from deduplicated miss-penalty decay.
    class PPEngine {
    public:
        explicit PPEngine(PPEngineConfig config = {}) : m_config(std::move(config)) {}

        void loadProfile(std::optional<LevelDifficultyProfile> const& profile);
        void reset();

        /// @brief Records a suppressed lethal yellow-on-red collision for P1 or P2.
        void onCollision(float playerX, uint32_t tick, uintptr_t obstacleKey = 0);

        /// @brief Advances section/choke tracking and recomputes live PP once per physics tick.
        void onPhysicsTick(float playerX, float progressPct, uint32_t tick);

        /// @brief Finalizes entered-and-clean final sections/chokes on level completion.
        void completeRun();

        /// @brief Copies engine totals and section states into `LivePPRunState`.
        void syncToState(LivePPRunState& state) const;

        /// @brief Returns and clears queued HUD feedback events.
        [[nodiscard]] std::vector<PPEvent> drainEvents();

        [[nodiscard]] bool hasProfile() const noexcept { return m_hasProfile; }
        [[nodiscard]] PPEngineConfig const& config() const noexcept { return m_config; }

    private:
        struct ChokeTracker {
            ChokePoint info;
            SectionStatus status = SectionStatus::Pending;
            bool entered = false;
            bool approachAnnounced = false;
        };

        void recomputeLivePP() noexcept;
        void markRangeDirty(float loX, float hiX);
        void emit(PPEventType type, float deltaPP, uint32_t chokeId, uint32_t tick);

        PPEngineConfig m_config;
        bool m_hasProfile = false;
        float m_maxPP = 0.f;

        std::vector<SectionRunState> m_sections;
        std::vector<bool> m_sectionEntered;
        std::vector<bool> m_sectionDirty;
        std::vector<ChokeTracker> m_chokes;

        float m_earnedBasePP = 0.f;
        float m_currentPP = 0.f;
        uint32_t m_rawMissCount = 0;
        float m_effectiveMisses = 0.f;
        uint32_t m_cleanChokes = 0;
        uint32_t m_cleanSections = 0;
        uint32_t m_failedSections = 0;
        ChokeHudStatus m_chokeHudStatus = ChokeHudStatus::Clean;

        bool m_wouldDieTick = false;
        bool m_deadLastTick = false;
        bool m_pendingMiss = false;
        float m_pendingMissWeight = 1.0f;
        uint32_t m_pendingMissChokeId = 0;
        bool m_hasLastMiss = false;
        uint32_t m_lastMissTick = 0;
        uintptr_t m_lastMissObstacleKey = 0;

        bool m_hasLastX = false;
        float m_lastX = 0.f;
        uint32_t m_lastTick = 0;

        std::vector<PPEvent> m_events;
    };

} // namespace gdpp::core
