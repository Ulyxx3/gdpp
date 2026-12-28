#pragma once

#include "Types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gdpp::core {

    enum class ObjectCategory : uint8_t {
        Solid,
        Hazard,
        Slope,
        Pad,
        Orb,
        Portal,
        Trigger,
        Decoration
    };

    enum class PadType : uint8_t {
        None,
        Yellow,
        Pink,
        Red,
        Blue,
        Spider
    };

    enum class OrbType : uint8_t {
        None,
        Yellow,
        Pink,
        Red,
        Blue,
        Green,
        Black,
        GreenDash,
        PinkDash,
        Spider
    };

    enum class PortalType : uint8_t {
        None,
        Cube,
        Ship,
        Ball,
        UFO,
        Wave,
        Robot,
        Spider,
        Swing,
        GravityNormal,
        GravityFlipped,
        Mini,
        NormalSize,
        Speed05x,
        Speed1x,
        Speed2x,
        Speed3x,
        Speed4x,
        DualOn,
        DualOff
    };

    struct AABB {
        float minX = 0.f;
        float minY = 0.f;
        float maxX = 0.f;
        float maxY = 0.f;

        [[nodiscard]] constexpr bool intersects(AABB const& other) const noexcept {
            return minX < other.maxX && maxX > other.minX && minY < other.maxY && maxY > other.minY;
        }
    };

    struct LevelObject {
        int32_t id = 0;
        uint32_t index = 0;
        float x = 0.f;
        float y = 0.f;
        float rotationDeg = 0.f;
        float scaleX = 1.f;
        float scaleY = 1.f;
        bool flipX = false;
        bool flipY = false;
        bool isPassable = false;
        bool noTouch = false;

        ObjectCategory category = ObjectCategory::Decoration;
        PadType padType = PadType::None;
        OrbType orbType = OrbType::None;
        PortalType portalType = PortalType::None;
        uint8_t slopeDir = 0; // 0: BR-corner (/), 1: BL-corner (\), 2: TL-corner (/ceil), 3: TR-corner (\ceil)

        float hitboxW = 0.f;
        float hitboxH = 0.f;
        float hitboxOffsetX = 0.f;
        float hitboxOffsetY = 0.f;
        float circleRadius = 0.f;

        std::vector<int32_t> groups;
    };

    struct MoveTrigger {
        float triggerX = 0.f;
        int32_t targetGroup = 0;
        float dx = 0.f;
        float dy = 0.f;
        float durationSec = 0.f;
        bool touchTriggered = false;
    };

    struct ToggleTrigger {
        float triggerX = 0.f;
        int32_t targetGroup = 0;
        bool activate = false;
        bool touchTriggered = false;
    };

    struct LevelHeader {
        PlayerMode startMode = PlayerMode::Cube;
        float startSpeedMult = 1.0f;
        bool startMini = false;
        bool startFlipped = false;
        bool startDual = false;
    };

    struct GroupTransform {
        float dx = 0.f;
        float dy = 0.f;
        bool enabled = true;
    };

    struct LevelParseResult {
        bool ok = false;
        std::string error;
    };

    struct ObjectClassification {
        ObjectCategory category = ObjectCategory::Decoration;
        PadType padType = PadType::None;
        OrbType orbType = OrbType::None;
        PortalType portalType = PortalType::None;
        uint8_t slopeDir = 0;
        float hitboxW = 0.f;
        float hitboxH = 0.f;
        float hitboxOffsetX = 0.f;
        float hitboxOffsetY = 0.f;
        float circleRadius = 0.f;
        bool isPassable = false;
    };

    /// @brief Maps a RobTop GD object ID to its physical category and accurate shrunk hitbox dimensions.
    [[nodiscard]] ObjectClassification classifyObject(int32_t objectId) noexcept;

    /// @brief Pure C++23 representation of a Geometry Dash level with spatial indexing & trigger timeline.
    class LevelData {
    public:
        static constexpr float SPATIAL_BUCKET_WIDTH = 100.f;

        LevelHeader header;
        std::vector<LevelObject> objects;
        std::vector<MoveTrigger> moveTriggers;
        std::vector<ToggleTrigger> toggleTriggers;
        uint32_t complexTriggerCount = 0;
        float levelEndX = 0.f;
        float ceilingY = 3000.f; // Open by default unless a ceiling exists or mode bounds apply.

        /// @brief Decodes URL-safe Base64 -> gzip/zlib inflate -> parses header/objects/triggers.
        [[nodiscard]] LevelParseResult parseLevelString(std::string_view encoded);

        /// @brief Parses an already-decompressed GD level string (`header;obj;obj;...`).
        [[nodiscard]] LevelParseResult parseDecompressed(std::string_view raw);

        /// @brief Appends an object (classifying hitbox automatically if `classify` is true).
        void addObject(LevelObject obj, bool autoClassify = true);

        /// @brief Sorts triggers, computes `levelEndX`, and builds the 100-unit X spatial hash index.
        void finalize();

        /// @brief Evaluates deterministic Move/Toggle state for `groupId` at `(playerX, timeSec)`.
        [[nodiscard]] GroupTransform evaluateGroupTransform(
            int32_t groupId,
            float playerX,
            double timeSec
        ) const;

        /// @brief Evaluates net displacement and active state for an object considering its groups.
        [[nodiscard]] GroupTransform evaluateObjectTransform(
            LevelObject const& obj,
            float playerX,
            double timeSec
        ) const;

        /// @brief Returns object indices whose base X spans intersect `[minX, maxX]`.
        void querySpatialRange(float minX, float maxX, std::vector<uint32_t>& outIndices) const;

        /// @brief Returns an iterator-friendly bucket lookup for hot physics loops (no allocation).
        [[nodiscard]] const std::vector<uint32_t>* bucketAt(int32_t bucketIdx) const noexcept;
        [[nodiscard]] int32_t worldXToBucket(float x) const noexcept;
        [[nodiscard]] int32_t maxBucketIndex() const noexcept {
            return static_cast<int32_t>(m_spatialBuckets.size()) - 1;
        }

        /// @brief Computes axis-aligned world hitbox for an object at `(ox, oy)`.
        [[nodiscard]] static AABB computeObjectAABB(
            LevelObject const& obj,
            float ox,
            float oy
        ) noexcept;

        /// @brief Base64 URL-safe decoder exposed for tests and tooling.
        [[nodiscard]] static std::optional<std::vector<uint8_t>> base64UrlDecode(std::string_view input);

        /// @brief Base64 URL-safe encoder + gzip compressor helper (available when ZLIB is linked).
        [[nodiscard]] static std::optional<std::string> gzipAndBase64UrlEncode(std::string_view raw);

    private:
        void clear();
        void buildSpatialIndex();
        void parseHeaderRecord(std::string_view record);
        void parseObjectRecord(std::string_view record);

        std::vector<std::vector<uint32_t>> m_spatialBuckets;
        std::unordered_map<int32_t, std::vector<uint32_t>> m_movesByGroup;
        std::unordered_map<int32_t, std::vector<uint32_t>> m_togglesByGroup;
        float m_bucketOriginX = 0.f;
    };

} // namespace gdpp::core
