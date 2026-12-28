#include "LevelData.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>

#ifdef GDPP_HAS_ZLIB
#include <zlib.h>
#endif

namespace gdpp::core {

    namespace {

        bool parseFloatFast(std::string_view sv, float& out) {
            if (sv.empty()) {
                return false;
            }
            // Fallback via null-terminated buffer for complete cross-stdlib compatibility.
            std::string tmp(sv);
            char* end = nullptr;
            float val = std::strtof(tmp.c_str(), &end);
            if (end == tmp.c_str()) {
                return false;
            }
            if (!std::isfinite(val)) {
                return false;
            }
            out = val;
            return true;
        }

        bool parseIntFast(std::string_view sv, int32_t& out) {
            if (sv.empty()) {
                return false;
            }
            auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), out);
            if (ec == std::errc{}) {
                return true;
            }
            // Some GD level strings encode integer keys as floats like "1.0".
            float fv = 0.f;
            if (parseFloatFast(sv, fv)) {
                out = static_cast<int32_t>(std::lround(fv));
                return true;
            }
            return false;
        }

        void splitChar(std::string_view sv, char delim, auto&& fn) {
            size_t start = 0;
            while (start <= sv.size()) {
                size_t pos = sv.find(delim, start);
                if (pos == std::string_view::npos) {
                    fn(sv.substr(start));
                    break;
                }
                fn(sv.substr(start, pos - start));
                start = pos + 1;
            }
        }

        constexpr int8_t b64Index(unsigned char c) noexcept {
            if (c >= 'A' && c <= 'Z') return static_cast<int8_t>(c - 'A');
            if (c >= 'a' && c <= 'z') return static_cast<int8_t>(c - 'a' + 26);
            if (c >= '0' && c <= '9') return static_cast<int8_t>(c - '0' + 52);
            if (c == '-' || c == '+') return 62;
            if (c == '_' || c == '/') return 63;
            return -1;
        }

#ifdef GDPP_HAS_ZLIB
        constexpr std::string_view B64_URL_CHARS =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
#endif

        float speedEnumToMult(int32_t kA4) noexcept {
            switch (kA4) {
                case 1: return 0.5f;
                case 2: return 2.0f;
                case 3: return 3.0f;
                case 4: return 4.0f;
                case 0:
                default: return 1.0f;
            }
        }

        PlayerMode modeEnumToPlayerMode(int32_t kA2) noexcept {
            switch (kA2) {
                case 1: return PlayerMode::Ship;
                case 2: return PlayerMode::Ball;
                case 3: return PlayerMode::UFO;
                case 4: return PlayerMode::Wave;
                case 5: return PlayerMode::Robot;
                case 6: return PlayerMode::Spider;
                case 7: return PlayerMode::Swing;
                case 0:
                default: return PlayerMode::Cube;
            }
        }

        bool isComplex22TriggerId(int32_t id) noexcept {
            switch (id) {
                case 1268: // Spawn
                case 1346: // Rotate
                case 1347: // Follow
                case 1814: // Follow Player Y
                case 1815: // Collision
                case 1912: // Random
                case 3016: // Advanced Random
                    return true;
                default:
                    return false;
            }
        }

    } // namespace

    ObjectClassification classifyObject(int32_t objectId) noexcept {
        ObjectClassification c;

        // Standard full spikes — critical: shrunk red hitbox ~6x12 centered slightly below middle.
        switch (objectId) {
            case 8:
            case 103:
            case 135:
            case 144:
            case 145:
            case 177:
            case 178:
            case 179:
            case 205:
            case 216:
            case 217:
            case 218:
            case 392:
            case 393:
            case 421:
            case 422:
            case 458:
            case 459:
            case 460:
            case 675:
            case 676:
            case 677:
            case 1715:
            case 1716:
            case 1717:
            case 1718:
            case 1719:
            case 1720:
            case 1721:
            case 1722:
            case 1723:
            case 1724:
            case 1725:
            case 1726:
            case 1727:
            case 1728:
            case 1729:
            case 1730:
            case 1731:
            case 1732:
            case 1733:
                c.category = ObjectCategory::Hazard;
                c.hitboxW = 6.f;
                c.hitboxH = 12.f;
                c.hitboxOffsetY = -2.f;
                return c;
            // Half / mini spikes
            case 39:
                c.category = ObjectCategory::Hazard;
                c.hitboxW = 6.f;
                c.hitboxH = 6.f;
                c.hitboxOffsetY = -6.f;
                return c;
            // Small sawblades / gears
            case 89:
            case 184:
            case 187:
            case 398:
            case 679:
            case 741:
            case 1620:
            case 1706:
            case 1709:
            case 1735:
                c.category = ObjectCategory::Hazard;
                c.circleRadius = 18.f;
                return c;
            // Medium sawblades / gears
            case 88:
            case 98:
            case 183:
            case 186:
            case 397:
            case 678:
            case 740:
            case 1619:
            case 1705:
            case 1708:
            case 1734:
                c.category = ObjectCategory::Hazard;
                c.circleRadius = 26.f;
                return c;
            // Large sawblades / gears
            case 185:
            case 188:
            case 399:
            case 680:
            case 742:
            case 1707:
            case 1710:
            case 1736:
                c.category = ObjectCategory::Hazard;
                c.circleRadius = 36.f;
                return c;
            // Half-slab solid block
            case 40:
                c.category = ObjectCategory::Solid;
                c.hitboxW = 30.f;
                c.hitboxH = 15.f;
                c.hitboxOffsetY = 7.5f;
                return c;
            // Solid 30x30 blocks
            case 1:
            case 2:
            case 3:
            case 4:
            case 5:
            case 6:
            case 7:
            case 62:
            case 63:
            case 64:
            case 65:
            case 66:
            case 68:
            case 69:
            case 70:
            case 71:
            case 72:
            case 73:
            case 83:
            case 195:
            case 211:
            case 280:
            case 467:
            case 468:
            case 469:
            case 470:
            case 471:
            case 472:
            case 503:
            case 504:
            case 505:
            case 1191:
            case 1816:
                c.category = ObjectCategory::Solid;
                c.hitboxW = 30.f;
                c.hitboxH = 30.f;
                return c;
            // Pads
            case 35:
                c.category = ObjectCategory::Pad;
                c.padType = PadType::Yellow;
                c.hitboxW = 26.f;
                c.hitboxH = 8.f;
                c.hitboxOffsetY = -11.f;
                return c;
            case 140:
                c.category = ObjectCategory::Pad;
                c.padType = PadType::Pink;
                c.hitboxW = 26.f;
                c.hitboxH = 8.f;
                c.hitboxOffsetY = -11.f;
                return c;
            case 1332:
                c.category = ObjectCategory::Pad;
                c.padType = PadType::Red;
                c.hitboxW = 26.f;
                c.hitboxH = 8.f;
                c.hitboxOffsetY = -11.f;
                return c;
            case 67:
                c.category = ObjectCategory::Pad;
                c.padType = PadType::Blue;
                c.hitboxW = 26.f;
                c.hitboxH = 8.f;
                c.hitboxOffsetY = -11.f;
                return c;
            case 3005:
                c.category = ObjectCategory::Pad;
                c.padType = PadType::Spider;
                c.hitboxW = 26.f;
                c.hitboxH = 8.f;
                c.hitboxOffsetY = -11.f;
                return c;
            // Orbs
            case 36:
                c.category = ObjectCategory::Orb;
                c.orbType = OrbType::Yellow;
                c.circleRadius = 20.f;
                return c;
            case 141:
                c.category = ObjectCategory::Orb;
                c.orbType = OrbType::Pink;
                c.circleRadius = 20.f;
                return c;
            case 1333:
                c.category = ObjectCategory::Orb;
                c.orbType = OrbType::Red;
                c.circleRadius = 20.f;
                return c;
            case 84:
                c.category = ObjectCategory::Orb;
                c.orbType = OrbType::Blue;
                c.circleRadius = 20.f;
                return c;
            case 1022:
                c.category = ObjectCategory::Orb;
                c.orbType = OrbType::Green;
                c.circleRadius = 20.f;
                return c;
            case 1330:
                c.category = ObjectCategory::Orb;
                c.orbType = OrbType::Black;
                c.circleRadius = 20.f;
                return c;
            case 1704:
                c.category = ObjectCategory::Orb;
                c.orbType = OrbType::GreenDash;
                c.circleRadius = 20.f;
                return c;
            case 1751:
                c.category = ObjectCategory::Orb;
                c.orbType = OrbType::PinkDash;
                c.circleRadius = 20.f;
                return c;
            case 3004:
                c.category = ObjectCategory::Orb;
                c.orbType = OrbType::Spider;
                c.circleRadius = 20.f;
                return c;
            // Gamemode portals
            case 12:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::Cube;
                c.hitboxW = 28.f;
                c.hitboxH = 90.f;
                return c;
            case 13:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::Ship;
                c.hitboxW = 28.f;
                c.hitboxH = 90.f;
                return c;
            case 47:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::Ball;
                c.hitboxW = 28.f;
                c.hitboxH = 90.f;
                return c;
            case 111:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::UFO;
                c.hitboxW = 28.f;
                c.hitboxH = 90.f;
                return c;
            case 660:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::Wave;
                c.hitboxW = 28.f;
                c.hitboxH = 90.f;
                return c;
            case 745:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::Robot;
                c.hitboxW = 28.f;
                c.hitboxH = 90.f;
                return c;
            case 1331:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::Spider;
                c.hitboxW = 28.f;
                c.hitboxH = 90.f;
                return c;
            case 1933:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::Swing;
                c.hitboxW = 28.f;
                c.hitboxH = 90.f;
                return c;
            // Gravity portals
            case 10:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::GravityNormal;
                c.hitboxW = 28.f;
                c.hitboxH = 90.f;
                return c;
            case 11:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::GravityFlipped;
                c.hitboxW = 28.f;
                c.hitboxH = 90.f;
                return c;
            // Size portals
            case 99:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::NormalSize;
                c.hitboxW = 28.f;
                c.hitboxH = 90.f;
                return c;
            case 101:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::Mini;
                c.hitboxW = 28.f;
                c.hitboxH = 90.f;
                return c;
            // Speed portals
            case 200:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::Speed05x;
                c.hitboxW = 30.f;
                c.hitboxH = 90.f;
                return c;
            case 201:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::Speed1x;
                c.hitboxW = 30.f;
                c.hitboxH = 90.f;
                return c;
            case 202:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::Speed2x;
                c.hitboxW = 30.f;
                c.hitboxH = 90.f;
                return c;
            case 203:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::Speed3x;
                c.hitboxW = 30.f;
                c.hitboxH = 90.f;
                return c;
            case 1334:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::Speed4x;
                c.hitboxW = 30.f;
                c.hitboxH = 90.f;
                return c;
            // Dual portals
            case 286:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::DualOn;
                c.hitboxW = 28.f;
                c.hitboxH = 90.f;
                return c;
            case 287:
                c.category = ObjectCategory::Portal;
                c.portalType = PortalType::DualOff;
                c.hitboxW = 28.f;
                c.hitboxH = 90.f;
                return c;
            // Deterministic triggers
            case 901:
            case 1049:
                c.category = ObjectCategory::Trigger;
                return c;
            default:
                break;
        }

        // Additional 2.0/2.1 solid block ID ranges.
        if ((objectId >= 681 && objectId <= 700) ||
            (objectId >= 1228 && objectId <= 1260)) {
            c.category = ObjectCategory::Solid;
            c.hitboxW = 30.f;
            c.hitboxH = 30.f;
            return c;
        }

        // Common slope ID ranges in GD.
        if ((objectId >= 289 && objectId <= 299) ||
            (objectId >= 309 && objectId <= 316) ||
            (objectId >= 321 && objectId <= 328) ||
            (objectId >= 331 && objectId <= 354) ||
            objectId == 483 || objectId == 484 ||
            (objectId >= 653 && objectId <= 659) ||
            objectId == 665 || objectId == 666 ||
            (objectId >= 710 && objectId <= 729) ||
            (objectId >= 886 && objectId <= 893) ||
            (objectId >= 1338 && objectId <= 1346)) {
            c.category = ObjectCategory::Slope;
            c.hitboxW = 30.f;
            c.hitboxH = 30.f;
            c.slopeDir = 0;
            return c;
        }

        if (isComplex22TriggerId(objectId)) {
            c.category = ObjectCategory::Trigger;
            return c;
        }

        c.category = ObjectCategory::Decoration;
        return c;
    }

    std::optional<std::vector<uint8_t>> LevelData::base64UrlDecode(std::string_view input) {
        std::vector<uint8_t> out;
        out.reserve((input.size() * 3) / 4);

        uint32_t buffer = 0;
        int bits = 0;
        for (char ch : input) {
            if (ch == '=' || ch == '\n' || ch == '\r' || ch == ' ' || ch == '\t') {
                continue;
            }
            int8_t val = b64Index(static_cast<unsigned char>(ch));
            if (val < 0) {
                return std::nullopt;
            }
            buffer = (buffer << 6) | static_cast<uint32_t>(val);
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                out.push_back(static_cast<uint8_t>((buffer >> bits) & 0xFFu));
            }
        }
        return out;
    }

    std::optional<std::string> LevelData::gzipAndBase64UrlEncode(std::string_view raw) {
#ifdef GDPP_HAS_ZLIB
        z_stream zs{};
        if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
            return std::nullopt;
        }
        zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(raw.data()));
        zs.avail_in = static_cast<uInt>(raw.size());

        std::vector<uint8_t> compressed;
        std::array<uint8_t, 8192> chunk{};
        int ret = Z_OK;
        do {
            zs.next_out = chunk.data();
            zs.avail_out = static_cast<uInt>(chunk.size());
            ret = deflate(&zs, Z_FINISH);
            if (ret == Z_STREAM_ERROR) {
                deflateEnd(&zs);
                return std::nullopt;
            }
            size_t produced = chunk.size() - zs.avail_out;
            compressed.insert(compressed.end(), chunk.begin(), chunk.begin() + produced);
        } while (ret != Z_STREAM_END);
        deflateEnd(&zs);

        std::string encoded;
        encoded.reserve(((compressed.size() + 2) / 3) * 4);
        size_t i = 0;
        while (i < compressed.size()) {
            uint32_t a = compressed[i++];
            uint32_t b = (i < compressed.size()) ? compressed[i++] : 0;
            uint32_t c = (i < compressed.size()) ? compressed[i++] : 0;
            size_t rem = (i <= compressed.size()) ? 3 : 0;
            (void)rem;

            uint32_t triple = (a << 16) | (b << 8) | c;
            encoded.push_back(B64_URL_CHARS[(triple >> 18) & 0x3Fu]);
            encoded.push_back(B64_URL_CHARS[(triple >> 12) & 0x3Fu]);
            encoded.push_back(B64_URL_CHARS[(triple >> 6) & 0x3Fu]);
            encoded.push_back(B64_URL_CHARS[triple & 0x3Fu]);
        }
        size_t mod = compressed.size() % 3;
        if (mod == 1) {
            encoded[encoded.size() - 2] = '=';
            encoded[encoded.size() - 1] = '=';
        } else if (mod == 2) {
            encoded[encoded.size() - 1] = '=';
        }
        return encoded;
#else
        (void)raw;
        return std::nullopt;
#endif
    }

    void LevelData::clear() {
        header = LevelHeader{};
        objects.clear();
        moveTriggers.clear();
        toggleTriggers.clear();
        complexTriggerCount = 0;
        levelEndX = 0.f;
        m_spatialBuckets.clear();
        m_movesByGroup.clear();
        m_togglesByGroup.clear();
        m_bucketOriginX = 0.f;
    }

    LevelParseResult LevelData::parseLevelString(std::string_view encoded) {
        if (encoded.empty()) {
            return {false, "Empty level string"};
        }
#ifndef GDPP_HAS_ZLIB
        return {false, "ZLIB not linked; use ZipUtils::decompressString + parseDecompressed()"};
#else
        auto decoded = base64UrlDecode(encoded);
        if (!decoded.has_value() || decoded->empty()) {
            return {false, "Failed to Base64 URL-decode m_levelString"};
        }

        z_stream zs{};
        // 32 + MAX_WBITS auto-detects both gzip and zlib wrappers.
        if (inflateInit2(&zs, 32 + MAX_WBITS) != Z_OK) {
            return {false, "inflateInit2 failed"};
        }

        zs.next_in = decoded->data();
        zs.avail_in = static_cast<uInt>(decoded->size());

        std::string inflated;
        std::array<char, 16384> chunk{};
        int ret = Z_OK;
        constexpr size_t MAX_INFLATED_BYTES = 64u * 1024u * 1024u; // Safety cap: 64 MB
        do {
            zs.next_out = reinterpret_cast<Bytef*>(chunk.data());
            zs.avail_out = static_cast<uInt>(chunk.size());
            ret = inflate(&zs, 0);
            if (ret == Z_DATA_ERROR || ret == Z_MEM_ERROR || ret == Z_STREAM_ERROR || ret == Z_NEED_DICT) {
                inflateEnd(&zs);
                return {false, "Failed to decompress level string (zlib/gzip error)"};
            }
            size_t produced = chunk.size() - zs.avail_out;
            if (inflated.size() + produced > MAX_INFLATED_BYTES) {
                inflateEnd(&zs);
                return {false, "Decompressed level string exceeds 64 MB safety limit"};
            }
            inflated.append(chunk.data(), produced);
        } while (ret != Z_STREAM_END);

        inflateEnd(&zs);
        return parseDecompressed(inflated);
#endif
    }

    LevelParseResult LevelData::parseDecompressed(std::string_view raw) {
        clear();
        if (raw.empty()) {
            return {false, "Empty decompressed level string"};
        }

        bool first = true;
        splitChar(raw, ';', [&](std::string_view record) {
            if (record.empty()) {
                return;
            }
            if (first) {
                first = false;
                if (record.find("kS") != std::string_view::npos ||
                    record.find("kA") != std::string_view::npos) {
                    parseHeaderRecord(record);
                    return;
                }
            }
            parseObjectRecord(record);
        });

        finalize();
        return {true, {}};
    }

    void LevelData::parseHeaderRecord(std::string_view record) {
        std::vector<std::string_view> tokens;
        splitChar(record, ',', [&](std::string_view tok) { tokens.push_back(tok); });

        for (size_t i = 0; i + 1 < tokens.size(); i += 2) {
            std::string_view key = tokens[i];
            std::string_view val = tokens[i + 1];
            int32_t iv = 0;
            if (key == "kA2" && parseIntFast(val, iv)) {
                header.startMode = modeEnumToPlayerMode(iv);
            } else if (key == "kA4" && parseIntFast(val, iv)) {
                header.startSpeedMult = speedEnumToMult(iv);
            } else if (key == "kA3" && parseIntFast(val, iv)) {
                header.startMini = (iv != 0);
            } else if (key == "kA11" && parseIntFast(val, iv)) {
                header.startFlipped = (iv != 0);
            } else if (key == "kA8" && parseIntFast(val, iv)) {
                header.startDual = (iv != 0);
            }
        }
    }

    void LevelData::parseObjectRecord(std::string_view record) {
        std::vector<std::string_view> tokens;
        splitChar(record, ',', [&](std::string_view tok) { tokens.push_back(tok); });
        if (tokens.size() < 2) {
            return;
        }

        LevelObject obj;
        float uniformScale = 1.f;
        bool hasScaleX = false;
        bool hasScaleY = false;

        int32_t targetGroup = 0;
        float moveDx = 0.f;
        float moveDy = 0.f;
        float moveDuration = 0.f;
        bool touchTriggered = false;
        bool activateGroup = false;

        for (size_t i = 0; i + 1 < tokens.size(); i += 2) {
            int32_t key = 0;
            if (!parseIntFast(tokens[i], key)) {
                continue;
            }
            std::string_view val = tokens[i + 1];
            switch (key) {
                case 1: parseIntFast(val, obj.id); break;
                case 2: parseFloatFast(val, obj.x); break;
                case 3: parseFloatFast(val, obj.y); break;
                case 4: {
                    int32_t iv = 0;
                    if (parseIntFast(val, iv)) obj.flipX = (iv != 0);
                    break;
                }
                case 5: {
                    int32_t iv = 0;
                    if (parseIntFast(val, iv)) obj.flipY = (iv != 0);
                    break;
                }
                case 6: parseFloatFast(val, obj.rotationDeg); break;
                case 10: parseFloatFast(val, moveDuration); break;
                case 11: {
                    int32_t iv = 0;
                    if (parseIntFast(val, iv)) touchTriggered = (iv != 0);
                    break;
                }
                case 28: parseFloatFast(val, moveDx); break;
                case 29: parseFloatFast(val, moveDy); break;
                case 32: parseFloatFast(val, uniformScale); break;
                case 51: parseIntFast(val, targetGroup); break;
                case 56: {
                    int32_t iv = 0;
                    if (parseIntFast(val, iv)) activateGroup = (iv != 0);
                    break;
                }
                case 57:
                    splitChar(val, '.', [&](std::string_view gsv) {
                        int32_t gid = 0;
                        if (parseIntFast(gsv, gid) && gid > 0) {
                            obj.groups.push_back(gid);
                        }
                    });
                    break;
                case 121: {
                    int32_t iv = 0;
                    if (parseIntFast(val, iv)) obj.noTouch = (iv != 0);
                    break;
                }
                case 128:
                    if (parseFloatFast(val, obj.scaleX)) hasScaleX = true;
                    break;
                case 129:
                    if (parseFloatFast(val, obj.scaleY)) hasScaleY = true;
                    break;
                default:
                    break;
            }
        }

        if (!hasScaleX) obj.scaleX = uniformScale;
        if (!hasScaleY) obj.scaleY = uniformScale;
        if (obj.scaleX <= 0.f) obj.scaleX = 1.f;
        if (obj.scaleY <= 0.f) obj.scaleY = 1.f;

        if (obj.id == 901 && targetGroup > 0) {
            moveTriggers.push_back(MoveTrigger{
                .triggerX = obj.x,
                .targetGroup = targetGroup,
                .dx = moveDx,
                .dy = moveDy,
                .durationSec = std::max(0.f, moveDuration),
                .touchTriggered = touchTriggered
            });
            return;
        }
        if (obj.id == 1049 && targetGroup > 0) {
            toggleTriggers.push_back(ToggleTrigger{
                .triggerX = obj.x,
                .targetGroup = targetGroup,
                .activate = activateGroup,
                .touchTriggered = touchTriggered
            });
            return;
        }
        if (isComplex22TriggerId(obj.id)) {
            complexTriggerCount++;
            return;
        }

        addObject(std::move(obj), true);
    }

    void LevelData::addObject(LevelObject obj, bool autoClassify) {
        if (autoClassify) {
            auto cls = classifyObject(obj.id);
            obj.category = cls.category;
            obj.padType = cls.padType;
            obj.orbType = cls.orbType;
            obj.portalType = cls.portalType;
            obj.slopeDir = cls.slopeDir;
            obj.hitboxW = cls.hitboxW;
            obj.hitboxH = cls.hitboxH;
            obj.hitboxOffsetX = cls.hitboxOffsetX;
            obj.hitboxOffsetY = cls.hitboxOffsetY;
            obj.circleRadius = cls.circleRadius;
            obj.isPassable = cls.isPassable || obj.noTouch;
        }
        if (obj.category == ObjectCategory::Decoration) {
            return;
        }
        obj.index = static_cast<uint32_t>(objects.size());
        objects.push_back(std::move(obj));
    }

    void LevelData::finalize() {
        std::sort(moveTriggers.begin(), moveTriggers.end(), [](MoveTrigger const& a, MoveTrigger const& b) {
            return a.triggerX < b.triggerX;
        });
        std::sort(toggleTriggers.begin(), toggleTriggers.end(), [](ToggleTrigger const& a, ToggleTrigger const& b) {
            return a.triggerX < b.triggerX;
        });

        m_movesByGroup.clear();
        for (uint32_t i = 0; i < static_cast<uint32_t>(moveTriggers.size()); ++i) {
            if (!moveTriggers[i].touchTriggered) {
                m_movesByGroup[moveTriggers[i].targetGroup].push_back(i);
            }
        }
        m_togglesByGroup.clear();
        for (uint32_t i = 0; i < static_cast<uint32_t>(toggleTriggers.size()); ++i) {
            if (!toggleTriggers[i].touchTriggered) {
                m_togglesByGroup[toggleTriggers[i].targetGroup].push_back(i);
            }
        }

        levelEndX = 0.f;
        for (auto const& obj : objects) {
            levelEndX = std::max(levelEndX, obj.x + 120.f);
        }
        if (levelEndX <= 0.f) {
            levelEndX = 300.f;
        }

        buildSpatialIndex();
    }

    void LevelData::buildSpatialIndex() {
        m_spatialBuckets.clear();
        if (objects.empty()) {
            return;
        }

        float minX = objects.front().x;
        float maxX = objects.front().x;
        for (auto const& obj : objects) {
            minX = std::min(minX, obj.x);
            maxX = std::max(maxX, obj.x);
        }
        m_bucketOriginX = std::floor(minX / SPATIAL_BUCKET_WIDTH) * SPATIAL_BUCKET_WIDTH - SPATIAL_BUCKET_WIDTH;
        float paddedMaxX = maxX + SPATIAL_BUCKET_WIDTH * 2.f;

        // Expand bucket bounds for deterministic Move triggers so moved objects remain discoverable.
        for (auto const& mt : moveTriggers) {
            if (mt.dx < 0.f) m_bucketOriginX = std::min(m_bucketOriginX, minX + mt.dx - SPATIAL_BUCKET_WIDTH);
            if (mt.dx > 0.f) paddedMaxX = std::max(paddedMaxX, maxX + mt.dx + SPATIAL_BUCKET_WIDTH);
        }

        int32_t numBuckets = std::max(
            1,
            static_cast<int32_t>(std::ceil((paddedMaxX - m_bucketOriginX) / SPATIAL_BUCKET_WIDTH)) + 1
        );
        m_spatialBuckets.resize(static_cast<size_t>(numBuckets));

        for (auto const& obj : objects) {
            float halfSpan = std::max({obj.hitboxW * obj.scaleX * 0.5f, obj.circleRadius * std::max(obj.scaleX, obj.scaleY), 15.f});
            float objMinX = obj.x - halfSpan;
            float objMaxX = obj.x + halfSpan;
            for (int32_t gid : obj.groups) {
                auto it = m_movesByGroup.find(gid);
                if (it != m_movesByGroup.end()) {
                    for (uint32_t tidx : it->second) {
                        auto const& mt = moveTriggers[tidx];
                        if (mt.dx < 0.f) objMinX += mt.dx;
                        else objMaxX += mt.dx;
                    }
                }
            }
            int32_t b0 = std::clamp(worldXToBucket(objMinX), 0, numBuckets - 1);
            int32_t b1 = std::clamp(worldXToBucket(objMaxX), 0, numBuckets - 1);
            for (int32_t b = b0; b <= b1; ++b) {
                m_spatialBuckets[static_cast<size_t>(b)].push_back(obj.index);
            }
        }
    }

    int32_t LevelData::worldXToBucket(float x) const noexcept {
        return static_cast<int32_t>(std::floor((x - m_bucketOriginX) / SPATIAL_BUCKET_WIDTH));
    }

    const std::vector<uint32_t>* LevelData::bucketAt(int32_t bucketIdx) const noexcept {
        if (bucketIdx < 0 || bucketIdx >= static_cast<int32_t>(m_spatialBuckets.size())) {
            return nullptr;
        }
        return &m_spatialBuckets[static_cast<size_t>(bucketIdx)];
    }

    void LevelData::querySpatialRange(float minX, float maxX, std::vector<uint32_t>& outIndices) const {
        outIndices.clear();
        if (m_spatialBuckets.empty()) {
            return;
        }
        int32_t b0 = std::clamp(worldXToBucket(minX), 0, maxBucketIndex());
        int32_t b1 = std::clamp(worldXToBucket(maxX), 0, maxBucketIndex());
        for (int32_t b = b0; b <= b1; ++b) {
            auto const& bucket = m_spatialBuckets[static_cast<size_t>(b)];
            outIndices.insert(outIndices.end(), bucket.begin(), bucket.end());
        }
        std::sort(outIndices.begin(), outIndices.end());
        outIndices.erase(std::unique(outIndices.begin(), outIndices.end()), outIndices.end());
    }

    GroupTransform LevelData::evaluateGroupTransform(int32_t groupId, float playerX, double timeSec) const {
        GroupTransform tr;

        auto mit = m_movesByGroup.find(groupId);
        if (mit != m_movesByGroup.end()) {
            for (uint32_t idx : mit->second) {
                auto const& mt = moveTriggers[idx];
                if (playerX < mt.triggerX) {
                    break;
                }
                if (mt.durationSec <= 1e-4f) {
                    tr.dx += mt.dx;
                    tr.dy += mt.dy;
                } else {
                    // Approximate trigger activation time from X distance at nominal 1x speed when exact trigger tick isn't stored.
                    float elapsedApprox = std::max(0.f, (playerX - mt.triggerX) / 311.58f);
                    float t = std::clamp(elapsedApprox / mt.durationSec, 0.f, 1.f);
                    (void)timeSec;
                    tr.dx += mt.dx * t;
                    tr.dy += mt.dy * t;
                }
            }
        }

        auto tit = m_togglesByGroup.find(groupId);
        if (tit != m_togglesByGroup.end()) {
            for (uint32_t idx : tit->second) {
                auto const& tt = toggleTriggers[idx];
                if (playerX < tt.triggerX) {
                    break;
                }
                tr.enabled = tt.activate;
            }
        }

        return tr;
    }

    GroupTransform LevelData::evaluateObjectTransform(LevelObject const& obj, float playerX, double timeSec) const {
        GroupTransform net;
        if (obj.groups.empty() || (m_movesByGroup.empty() && m_togglesByGroup.empty())) {
            return net;
        }
        for (int32_t gid : obj.groups) {
            auto gt = evaluateGroupTransform(gid, playerX, timeSec);
            net.dx += gt.dx;
            net.dy += gt.dy;
            if (!gt.enabled) {
                net.enabled = false;
            }
        }
        return net;
    }

    AABB LevelData::computeObjectAABB(LevelObject const& obj, float ox, float oy) noexcept {
        float w = obj.hitboxW * obj.scaleX;
        float h = obj.hitboxH * obj.scaleY;
        float offX = obj.hitboxOffsetX * obj.scaleX;
        float offY = obj.hitboxOffsetY * obj.scaleY;

        // Apply simple 90-degree rotation support cleanly (most GD hazards are 0/90/180/270 deg).
        float rad = obj.rotationDeg * 0.01745329251994329577f;
        float cs = std::cos(rad);
        float sn = std::sin(rad);
        float rotOffX = offX * cs + offY * sn;
        float rotOffY = -offX * sn + offY * cs;
        if (obj.flipX) rotOffX = -rotOffX;
        if (obj.flipY) rotOffY = -rotOffY;

        float effW = std::fabs(w * cs) + std::fabs(h * sn);
        float effH = std::fabs(w * sn) + std::fabs(h * cs);
        float cx = ox + rotOffX;
        float cy = oy + rotOffY;
        return AABB{cx - effW * 0.5f, cy - effH * 0.5f, cx + effW * 0.5f, cy + effH * 0.5f};
    }

} // namespace gdpp::core
