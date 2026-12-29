#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace gdpp::core {

    constexpr double PHYSICS_TPS = 240.0;
    constexpr double HALF_TICK_TPS = 480.0;
    constexpr uint32_t PROFILE_SCHEMA_VERSION = 4;

    enum class SessionMode : uint8_t {
        None,
        SafeNoclipPP,
        Autoplay,
        RecordBot,
        InEngineScan,
        InEngineAnalyze
    };

    /// @brief Converts GD 2.208+ `m_gameState.m_currentProgress` (480 half-ticks/s) to 240 TPS ticks.
    [[nodiscard]] constexpr uint32_t halfTicksToTicks(uint32_t rawHalfTickProgress) noexcept {
        return rawHalfTickProgress / 2u;
    }

    enum class PlayerMode : uint8_t {
        Cube,
        Ship,
        Ball,
        UFO,
        Wave,
        Robot,
        Spider,
        Swing
    };

    struct TickInput {
        uint32_t tick = 0;
        bool isPress = false;
        bool isPlayer2 = false;
    };

    struct ActionWindow {
        uint32_t tick = 0;
        float xPos = 0.f;
        bool isPress = false;
        uint16_t windowTicks = 0;
        float windowMs = 0.f;
        float localCps = 0.f;
        PlayerMode mode = PlayerMode::Cube;
        float speedMult = 1.f;
        bool isTransition = false;
        float strainValue = 0.f;
    };

    struct StrainBucket {
        float progressPct = 0.f;
        float startX = 0.f;
        float endX = 0.f;
        float strain = 0.f;
        float peakCps = 0.f;
        uint16_t minWindowTicks = 0;
        bool isChokePoint = false;
        bool isSpamSection = false;
        float ppWeight = 0.f;
    };

    struct ChokePoint {
        uint32_t id = 0;
        float startX = 0.f;
        float endX = 0.f;
        float peakX = 0.f;
        float progressPct = 0.f;
        float peakStrain = 0.f;
        uint16_t minWindowTicks = 0;
        float ppWeight = 0.f;
    };

    struct LevelDifficultyProfile {
        int32_t levelId = 0;
        int32_t levelVersion = 0;
        uint32_t schemaVersion = PROFILE_SCHEMA_VERSION;
        int32_t starsCount = 0;
        float starRating = 0.f;
        float maxPP = 0.f;
        float peakStrain = 0.f;
        float peakCps = 0.f;
        uint16_t minWindowTicks = 0;
        uint32_t actionCount = 0;
        uint32_t spamBucketCount = 0;
        float levelLengthX = 0.f;
        bool usedMacroFallback = false;
        bool inhumanFlag = false;
        std::string solverConfidence = "none";
        std::vector<StrainBucket> curve;
        std::vector<ChokePoint> chokePoints;
        // Local-only replay cache (not uploaded to Supabase)
        std::vector<TickInput> scannedInputs;
        std::vector<ActionWindow> scannedActions;

        [[nodiscard]] bool isRated() const noexcept { return starsCount > 0; }
    };

    // Local-only visual snapshot types for the Interactive Trajectory & Layout Editor
    enum class VisualHitboxKind : uint8_t {
        Solid,
        Passable,
        HazardRect,
        HazardCircle,
        HazardOBB,
        Slope,
        Orb,
        Pad,
        Portal
    };

    struct VisualHitbox {
        VisualHitboxKind kind = VisualHitboxKind::Solid;
        int32_t objectId = 0;
        float minX = 0.f;
        float minY = 0.f;
        float maxX = 0.f;
        float maxY = 0.f;
        std::array<float, 8> poly{}; // Up to 4 vertices (x0,y0,x1,y1,...)
        uint8_t polyCount = 0;       // 0 = rect/circle, 3 = triangle, 4 = quad/OBB
        float cx = 0.f;
        float cy = 0.f;
        float radius = 0.f;
        uint8_t subType = 0;         // Mode/orb/pad/slope hint
    };

    struct TrajectorySample {
        uint32_t tick = 0;
        float x = 0.f;
        float y = 0.f;
        float vy = 0.f;
        float rotation = 0.f;
        PlayerMode mode = PlayerMode::Cube;
        float speedMult = 1.f;
        bool isUpsideDown = false;
        bool isMini = false;
        bool isHolding = false;
        bool isDual = false;
        float p2x = 0.f;
        float p2y = 0.f;
        bool alive = true;
    };

    struct LevelVisualSnapshot {
        int32_t levelId = 0;
        int32_t levelVersion = 0;
        float levelEndX = 0.f;
        std::vector<VisualHitbox> hitboxes;
        std::vector<TrajectorySample> trajectory;
    };

    enum class SectionStatus : uint8_t {
        Pending,
        Clean,
        Failed
    };

    enum class ChokeHudStatus : uint8_t {
        Clean,
        Approaching,
        Cleared,
        Missed
    };

    enum class PPEventType : uint8_t {
        None,
        CleanSectionPassed,
        CleanChokePassed,
        MissPenaltyApplied,
        ApproachingChoke
    };

    struct PPEvent {
        PPEventType type = PPEventType::None;
        float deltaPP = 0.f;
        uint32_t chokeId = 0;
        uint32_t tick = 0;
    };

    struct SectionRunState {
        uint32_t sectionIndex = 0;
        float startX = 0.f;
        float endX = 0.f;
        float ppWeight = 0.f;
        bool isChokePoint = false;
        SectionStatus status = SectionStatus::Pending;
        uint32_t hitsInSection = 0;
    };

    struct RunIntegrityStatus {
        bool isRanked = true;
        std::vector<std::string> violations;

        void addViolation(std::string reason) {
            isRanked = false;
            violations.push_back(std::move(reason));
        }
    };

    struct NoclipCollisionEvent {
        float playerX = 0.f;
        uint32_t tick = 0;
        int32_t objectId = -1;
    };

    struct LivePPRunState {
        SessionMode mode = SessionMode::None;
        int32_t levelId = 0;
        int32_t levelVersion = 0;
        int32_t starsCount = 0;
        bool isRated = true;
        bool active = false;
        bool completed = false;
        bool autoplayHolding = false;
        uint32_t recordedInputCount = 0;
        float currentPP = 0.f;
        float earnedBasePP = 0.f;
        float maxPossiblePP = 0.f;
        float progressPct = 0.f;
        uint32_t totalNoclipMisses = 0;
        float effectiveMisses = 0.f;
        uint32_t deadTicks = 0;
        uint32_t totalTicks = 0;
        uint32_t currentTick = 0;
        uint32_t cleanChokes = 0;
        uint32_t totalChokes = 0;
        uint32_t cleanSections = 0;
        uint32_t failedSections = 0;
        ChokeHudStatus chokeHudStatus = ChokeHudStatus::Clean;
        RunIntegrityStatus integrity;
        std::vector<SectionRunState> sections;

        [[nodiscard]] float rankedPP() const noexcept {
            return (mode == SessionMode::SafeNoclipPP && isRated && integrity.isRanked) ? currentPP : 0.f;
        }
    };

    // V1 Player Profiles & Global Leaderboard types
    struct PlayerProfile {
        int32_t accountId = 0;
        std::string username;
        float totalPP = 0.f;
        int32_t globalRank = 0;
        int32_t playCount = 0;
        float bestPlayPP = 0.f;
        std::string updatedAt;
    };

    struct PlayerPPScore {
        std::string id;
        int32_t playerAccountId = 0;
        std::string playerName;
        int32_t levelId = 0;
        int32_t levelVersion = 0;
        std::string levelName;
        float starRating = 0.f;
        float earnedPP = 0.f;
        float weightedPP = 0.f;
        float maxPP = 0.f;
        uint32_t cleanChokes = 0;
        uint32_t totalChokes = 0;
        float noclipMisses = 0.f;
        float progressPct = 0.f;
        std::string achievedAt;
    };

} // namespace gdpp::core
