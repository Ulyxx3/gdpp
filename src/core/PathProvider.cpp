#include "PathProvider.hpp"
#include "PhysicsSim.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <unordered_map>

namespace gdpp::core {

    namespace {

        constexpr size_t RECENT_PRESS_CAP = 16;
        constexpr uint32_t SUSTAINED_WINDOW_TICKS = 120; // 0.50 s at 240 TPS
        constexpr uint32_t BURST_WINDOW_TICKS = 36;      // 0.15 s at 240 TPS

        struct PressHistory {
            std::array<uint32_t, RECENT_PRESS_CAP> ticks{};
            uint8_t head = 0;
            uint8_t count = 0;

            void push(uint32_t tick) noexcept {
                ticks[head] = tick;
                head = static_cast<uint8_t>((head + 1u) % RECENT_PRESS_CAP);
                if (count < RECENT_PRESS_CAP) {
                    ++count;
                }
            }

            [[nodiscard]] uint32_t countSince(uint32_t currentTick, uint32_t windowTicks) const noexcept {
                uint32_t c = 0;
                for (uint8_t i = 0; i < count; ++i) {
                    if (currentTick >= ticks[i] && (currentTick - ticks[i]) <= windowTicks) {
                        ++c;
                    }
                }
                return c;
            }
        };

        struct SearchNode {
            SimState state;
            PressHistory presses;
            int32_t parent = -1;
            uint32_t toggleTick = 0;
            bool toggledHere = false;
            bool newHoldState = false;
            bool inhumanUsed = false;
            float score = 0.f;
        };

        struct BucketKey {
            int32_t yBucket = 0;
            int32_t vyBucket = 0;
            uint8_t flags = 0; // mode (3 bits) | upsideDown | mini | holding | onGround

            bool operator==(BucketKey const& o) const noexcept {
                return yBucket == o.yBucket && vyBucket == o.vyBucket && flags == o.flags;
            }
        };

        struct BucketKeyHash {
            size_t operator()(BucketKey const& k) const noexcept {
                size_t h = static_cast<size_t>(k.yBucket) * 73856093u;
                h ^= static_cast<size_t>(k.vyBucket) * 19349663u;
                h ^= static_cast<size_t>(k.flags) * 83492791u;
                return h;
            }
        };

        BucketKey makeBucketKey(SimState const& s, bool holding) noexcept {
            BucketKey k;
            k.yBucket = static_cast<int32_t>(std::floor(s.y / 6.0f));
            k.vyBucket = static_cast<int32_t>(std::floor(s.vy / 1.5f));
            k.flags = static_cast<uint8_t>(static_cast<uint8_t>(s.mode) & 0x07u);
            if (s.isUpsideDown) k.flags |= (1u << 3);
            if (s.isMini) k.flags |= (1u << 4);
            if (holding) k.flags |= (1u << 5);
            if (s.isOnGround) k.flags |= (1u << 6);
            return k;
        }

        bool isHumanLegalToggle(
            SimState const& state,
            PressHistory const& presses,
            bool prevHold,
            bool nextHold,
            HumanConstraints const& human
        ) noexcept {
            if (prevHold == nextHold) {
                return true;
            }
            if (nextHold) {
                if (state.releaseTicks < human.minReleaseTicks) {
                    return false;
                }
                // Count existing presses in window + this new press.
                uint32_t sustained = presses.countSince(state.tick, SUSTAINED_WINDOW_TICKS) + 1u;
                uint32_t burst = presses.countSince(state.tick, BURST_WINDOW_TICKS) + 1u;
                float sustainedCps = static_cast<float>(sustained) / (static_cast<float>(SUSTAINED_WINDOW_TICKS) / 240.f);
                float burstCps = static_cast<float>(burst) / (static_cast<float>(BURST_WINDOW_TICKS) / 240.f);
                return sustainedCps <= human.maxSustainedCps && burstCps <= human.maxBurstCps;
            }
            // Releasing
            return state.holdTicks >= human.minHoldTicks;
        }

        std::vector<TickInput> reconstructInputs(std::vector<SearchNode> const& arena, int32_t nodeIdx) {
            std::vector<TickInput> inputs;
            for (int32_t cur = nodeIdx; cur >= 0; cur = arena[static_cast<size_t>(cur)].parent) {
                auto const& node = arena[static_cast<size_t>(cur)];
                if (node.toggledHere) {
                    inputs.push_back(TickInput{
                        .tick = node.toggleTick,
                        .isPress = node.newHoldState,
                        .isPlayer2 = false
                    });
                }
            }
            std::reverse(inputs.begin(), inputs.end());
            return inputs;
        }

        // ------------------------------------------------------------------
        // Lightweight zero-dependency JSON extraction helpers for replay files
        // ------------------------------------------------------------------
        void skipWs(std::string_view s, size_t& i) noexcept {
            while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) {
                ++i;
            }
        }

        std::optional<std::string_view> parseJsonObjectSlice(std::string_view s, size_t startBrace, size_t& endOut) {
            if (startBrace >= s.size() || s[startBrace] != '{') return std::nullopt;
            int depth = 0;
            bool inStr = false;
            for (size_t i = startBrace; i < s.size(); ++i) {
                char ch = s[i];
                if (inStr) {
                    if (ch == '\\' && i + 1 < s.size()) {
                        ++i;
                    } else if (ch == '"') {
                        inStr = false;
                    }
                    continue;
                }
                if (ch == '"') inStr = true;
                else if (ch == '{') ++depth;
                else if (ch == '}') {
                    --depth;
                    if (depth == 0) {
                        endOut = i + 1;
                        return s.substr(startBrace, endOut - startBrace);
                    }
                }
            }
            return std::nullopt;
        }

        std::optional<std::string_view> findJsonValueRaw(std::string_view obj, std::string_view key) {
            std::string needle = "\"" + std::string(key) + "\"";
            size_t pos = 0;
            while ((pos = obj.find(needle, pos)) != std::string_view::npos) {
                size_t afterKey = pos + needle.size();
                skipWs(obj, afterKey);
                if (afterKey < obj.size() && obj[afterKey] == ':') {
                    ++afterKey;
                    skipWs(obj, afterKey);
                    return obj.substr(afterKey);
                }
                pos = afterKey;
            }
            return std::nullopt;
        }

        std::optional<double> parseJsonNumber(std::string_view obj, std::string_view key) {
            auto val = findJsonValueRaw(obj, key);
            if (!val.has_value() || val->empty()) return std::nullopt;
            std::string tmp(val->substr(0, std::min<size_t>(val->size(), 48)));
            char* end = nullptr;
            double d = std::strtod(tmp.c_str(), &end);
            if (end == tmp.c_str() || !std::isfinite(d)) return std::nullopt;
            return d;
        }

        std::optional<bool> parseJsonBool(std::string_view obj, std::string_view key) {
            auto val = findJsonValueRaw(obj, key);
            if (!val.has_value() || val->empty()) return std::nullopt;
            if (val->starts_with("true")) return true;
            if (val->starts_with("false")) return false;
            if (val->front() == '1') return true;
            if (val->front() == '0') return false;
            return std::nullopt;
        }

        std::optional<std::string_view> findJsonArray(std::string_view root, std::string_view key) {
            auto val = findJsonValueRaw(root, key);
            if (!val.has_value() || val->empty() || val->front() != '[') return std::nullopt;
            int depth = 0;
            bool inStr = false;
            for (size_t i = 0; i < val->size(); ++i) {
                char ch = (*val)[i];
                if (inStr) {
                    if (ch == '\\' && i + 1 < val->size()) ++i;
                    else if (ch == '"') inStr = false;
                    continue;
                }
                if (ch == '"') inStr = true;
                else if (ch == '[') ++depth;
                else if (ch == ']') {
                    --depth;
                    if (depth == 0) {
                        return val->substr(0, i + 1);
                    }
                }
            }
            return std::nullopt;
        }

        void parseInputArray(
            std::string_view arr,
            double sourceFps,
            std::vector<TickInput>& outInputs
        ) {
            const double scale = (sourceFps > 1.0) ? (PHYSICS_TPS / sourceFps) : 1.0;
            size_t i = 0;
            while (i < arr.size()) {
                size_t brace = arr.find('{', i);
                if (brace == std::string_view::npos) break;
                size_t endBrace = 0;
                auto objOpt = parseJsonObjectSlice(arr, brace, endBrace);
                if (!objOpt.has_value()) break;
                i = endBrace;
                auto obj = *objOpt;

                auto frameOpt = parseJsonNumber(obj, "frame");
                if (!frameOpt.has_value()) frameOpt = parseJsonNumber(obj, "tick");
                if (!frameOpt.has_value()) continue;

                auto downOpt = parseJsonBool(obj, "down");
                if (!downOpt.has_value()) downOpt = parseJsonBool(obj, "press");
                if (!downOpt.has_value()) downOpt = parseJsonBool(obj, "hold");
                if (!downOpt.has_value()) continue;

                bool isP2 = parseJsonBool(obj, "2p").value_or(false)
                    || parseJsonBool(obj, "player2").value_or(false);

                // Ignore left/right platformer-only buttons if specified.
                auto btnOpt = parseJsonNumber(obj, "btn");
                if (btnOpt.has_value() && static_cast<int>(*btnOpt) != 1) continue;

                uint32_t tick = static_cast<uint32_t>(std::max(0.0, std::round(*frameOpt * scale)));
                outInputs.push_back(TickInput{
                    .tick = tick,
                    .isPress = *downOpt,
                    .isPlayer2 = isP2
                });
            }

            std::stable_sort(outInputs.begin(), outInputs.end(), [](TickInput const& a, TickInput const& b) {
                return a.tick < b.tick;
            });
        }

        std::string escapeJsonString(std::string_view s) {
            std::string out;
            out.reserve(s.size() + 8);
            for (char ch : s) {
                unsigned char c = static_cast<unsigned char>(ch);
                switch (ch) {
                    case '"':  out += "\\\""; break;
                    case '\\': out += "\\\\"; break;
                    case '\b': out += "\\b"; break;
                    case '\f': out += "\\f"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default:
                        if (c < 0x20) {
                            out += ' ';
                        } else {
                            out += ch;
                        }
                        break;
                }
            }
            return out;
        }

    } // namespace

    PathResult BeamSearchSolver::computePath(
        LevelData const& level,
        ProgressCallback const& onProgress,
        std::atomic<bool> const* cancelFlag
    ) {
        PathResult result;
        const auto startTime = std::chrono::steady_clock::now();

        std::vector<SearchNode> arena;
        arena.reserve(std::min<size_t>(m_config.maxNodeExpansions + 256u, 150000u));

        SearchNode root;
        root.state = PhysicsSim::makeInitialState(level);
        root.score = 0.f;
        arena.push_back(root);

        std::vector<int32_t> beam = {0};
        int32_t bestNodeIdx = 0;
        int32_t bestInhumanGoalIdx = -1;
        float bestX = root.state.x;
        float lastReportedProgress = -1.f;

        const float goalX = std::max(1.f, level.levelEndX);
        const uint32_t fineStep = std::max(1u, m_config.fineStepTicks);
        const uint32_t coarseStep = std::max(fineStep, m_config.coarseStepTicks);

        while (!beam.empty()) {
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
                result.cancelled = true;
                result.confidence = "cancelled";
                break;
            }

            double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - startTime).count();
            if (result.nodesExpanded >= m_config.maxNodeExpansions || elapsed >= m_config.timeBudgetSec) {
                result.confidence = "partial";
                break;
            }

            std::unordered_map<BucketKey, int32_t, BucketKeyHash> humanBuckets;
            std::unordered_map<BucketKey, int32_t, BucketKeyHash> inhumanBuckets;
            humanBuckets.reserve(m_config.beamWidth * 2u);
            inhumanBuckets.reserve(m_config.beamWidth);

            bool foundHumanGoal = false;
            int32_t humanGoalIdx = -1;
            int32_t inhumanGoalIdx = -1;

            for (int32_t parentIdx : beam) {
                const SearchNode parent = arena[static_cast<size_t>(parentIdx)];
                const bool prevHold = parent.state.wasHolding;

                // Use fine step ticks near upcoming hazards/orbs/pads/portals/solids.
                float lookAheadX = PhysicsSim::horizontalSpeed(parent.state.speedMult) * 0.25f;
                bool nearHazard = PhysicsSim::hasUpcomingInteractive(
                    level, parent.state.x - 15.f, parent.state.x + lookAheadX
                );
                uint32_t stepTicks = nearHazard ? fineStep : coarseStep;

                // For cube/robot/spider/ball/ufo/wave/ship/swing, test keeping state and toggling state.
                const std::array<bool, 2> choices = {prevHold, !prevHold};
                for (bool nextHold : choices) {
                    const bool toggled = (nextHold != prevHold);
                    const bool humanLegal = isHumanLegalToggle(
                        parent.state, parent.presses, prevHold, nextHold, m_config.human
                    );

                    SimState childState = parent.state;
                    PressHistory childPresses = parent.presses;
                    if (toggled && nextHold) {
                        childPresses.push(childState.tick);
                    }

                    bool survived = true;
                    float minClear = 120.f;
                    for (uint32_t s = 0; s < stepTicks; ++s) {
                        PhysicsSim::step(childState, level, nextHold);
                        if (childState.isDead) {
                            survived = false;
                            break;
                        }
                        if (nearHazard) {
                            minClear = std::min(minClear, PhysicsSim::minHazardClearance(childState, level));
                        }
                        if (childState.x >= goalX) {
                            break;
                        }
                    }

                    ++result.nodesExpanded;
                    if (!survived) {
                        continue;
                    }

                    bool usedInhuman = parent.inhumanUsed || !humanLegal;

                    // Center-of-window preference: reward clearance from red hitboxes and discourage frantic micro-taps.
                    float clearanceBonus = std::min(minClear, 45.f) * 0.18f;
                    float togglePenalty = 0.f;
                    if (toggled) {
                        if (minClear > 18.f) {
                            togglePenalty = nextHold ? 4.5f : 1.2f;
                        } else {
                            togglePenalty = nextHold ? 1.8f : 0.6f;
                        }
                    }
                    float inhumanPenalty = usedInhuman ? 120.f : 0.f;
                    float score = childState.x + clearanceBonus - togglePenalty - inhumanPenalty;

                    SearchNode child;
                    child.state = childState;
                    child.presses = childPresses;
                    child.parent = parentIdx;
                    child.toggleTick = parent.state.tick;
                    child.toggledHere = toggled;
                    child.newHoldState = nextHold;
                    child.inhumanUsed = usedInhuman;
                    child.score = score;

                    int32_t childIdx = static_cast<int32_t>(arena.size());
                    arena.push_back(child);

                    if (childState.x > bestX) {
                        bestX = childState.x;
                        bestNodeIdx = childIdx;
                    }

                    if (childState.x >= goalX) {
                        if (!usedInhuman) {
                            if (!foundHumanGoal || child.score > arena[static_cast<size_t>(humanGoalIdx)].score) {
                                foundHumanGoal = true;
                                humanGoalIdx = childIdx;
                            }
                        } else if (inhumanGoalIdx < 0 || child.score > arena[static_cast<size_t>(inhumanGoalIdx)].score) {
                            inhumanGoalIdx = childIdx;
                        }
                        continue;
                    }

                    auto key = makeBucketKey(childState, nextHold);
                    auto& mapRef = usedInhuman ? inhumanBuckets : humanBuckets;
                    auto it = mapRef.find(key);
                    if (it == mapRef.end() || child.score > arena[static_cast<size_t>(it->second)].score) {
                        mapRef[key] = childIdx;
                    }
                }

                if (result.nodesExpanded >= m_config.maxNodeExpansions) {
                    break;
                }
            }

            if (foundHumanGoal && humanGoalIdx >= 0) {
                result.solved = true;
                result.progressReached = 1.0f;
                result.inhumanFlag = false;
                result.confidence = (level.complexTriggerCount > 0 ? "medium" : "high");
                result.inputs = reconstructInputs(arena, humanGoalIdx);
                if (onProgress) {
                    onProgress(1.0f);
                }
                return result;
            }

            // Record best inhuman goal as fallback, but keep exploring while human-legal branches survive.
            if (inhumanGoalIdx >= 0) {
                if (bestInhumanGoalIdx < 0 ||
                    arena[static_cast<size_t>(inhumanGoalIdx)].score > arena[static_cast<size_t>(bestInhumanGoalIdx)].score) {
                    bestInhumanGoalIdx = inhumanGoalIdx;
                }
                bestNodeIdx = bestInhumanGoalIdx;
                bestX = goalX;
                if (humanBuckets.empty()) {
                    break;
                }
            }

            // Keep human-legal beam primarily, plus a fallback slice of inhuman branches
            // so future dead-ends in the human beam can still be rescued (with inhumanFlag = true).
            std::vector<int32_t> humanNext;
            humanNext.reserve(humanBuckets.size());
            for (auto const& kv : humanBuckets) {
                humanNext.push_back(kv.second);
            }
            std::sort(humanNext.begin(), humanNext.end(), [&](int32_t a, int32_t b) {
                return arena[static_cast<size_t>(a)].score > arena[static_cast<size_t>(b)].score;
            });

            std::vector<int32_t> inhumanNext;
            inhumanNext.reserve(inhumanBuckets.size());
            for (auto const& kv : inhumanBuckets) {
                inhumanNext.push_back(kv.second);
            }
            std::sort(inhumanNext.begin(), inhumanNext.end(), [&](int32_t a, int32_t b) {
                return arena[static_cast<size_t>(a)].score > arena[static_cast<size_t>(b)].score;
            });

            std::vector<int32_t> nextBeam;
            const size_t reserveInhuman = humanNext.empty()
                ? m_config.beamWidth
                : std::min<size_t>(inhumanNext.size(), std::max<size_t>(12u, m_config.beamWidth / 4u));
            const size_t humanQuota = (m_config.beamWidth > reserveInhuman)
                ? (m_config.beamWidth - reserveInhuman)
                : m_config.beamWidth;

            const size_t takeHuman = std::min(humanNext.size(), humanQuota);
            nextBeam.insert(nextBeam.end(), humanNext.begin(), humanNext.begin() + takeHuman);

            const size_t remaining = (m_config.beamWidth > nextBeam.size()) ? (m_config.beamWidth - nextBeam.size()) : 0u;
            const size_t takeInhuman = std::min(inhumanNext.size(), remaining);
            nextBeam.insert(nextBeam.end(), inhumanNext.begin(), inhumanNext.begin() + takeInhuman);
            beam = std::move(nextBeam);

            float prog = std::clamp(bestX / goalX, 0.f, 0.99f);
            if (onProgress && (prog - lastReportedProgress >= 0.02f)) {
                lastReportedProgress = prog;
                onProgress(prog);
            }
        }

        if (!result.cancelled && bestInhumanGoalIdx >= 0) {
            result.solved = true;
            result.progressReached = 1.0f;
            result.inhumanFlag = true;
            result.confidence = "medium";
            result.inputs = reconstructInputs(arena, bestInhumanGoalIdx);
            if (onProgress) {
                onProgress(1.0f);
            }
            return result;
        }

        result.progressReached = std::clamp(bestX / goalX, 0.f, 1.f);
        result.inhumanFlag = arena[static_cast<size_t>(bestNodeIdx)].inhumanUsed;
        result.inputs = reconstructInputs(arena, bestNodeIdx);
        if (!result.cancelled && result.confidence == "none") {
            result.confidence = "failed";
        }
        return result;
    }

    std::vector<TickInput> sanitizeTickInputs(std::vector<TickInput> inputs) {
        if (inputs.empty()) {
            return {};
        }

        std::stable_sort(inputs.begin(), inputs.end(), [](TickInput const& a, TickInput const& b) {
            if (a.tick != b.tick) return a.tick < b.tick;
            if (a.isPlayer2 != b.isPlayer2) return !a.isPlayer2 && b.isPlayer2;
            // On the same tick, release before press so a tap-release pair orders cleanly.
            return !a.isPress && b.isPress;
        });

        std::vector<TickInput> clean;
        clean.reserve(inputs.size());
        bool holdP1 = false;
        bool holdP2 = false;

        for (size_t i = 0; i < inputs.size();) {
            const uint32_t t = inputs[i].tick;
            const bool p2 = inputs[i].isPlayer2;
            size_t j = i + 1;
            bool hasPress = inputs[i].isPress;
            bool hasRelease = !inputs[i].isPress;
            while (j < inputs.size() && inputs[j].tick == t && inputs[j].isPlayer2 == p2) {
                if (inputs[j].isPress) hasPress = true;
                else hasRelease = true;
                ++j;
            }
            // Drop zero-tick press+release cancel pairs on the same frame.
            if (hasPress && hasRelease) {
                i = j;
                continue;
            }
            bool wantPress = hasPress;
            bool& curHold = p2 ? holdP2 : holdP1;
            if (wantPress != curHold) {
                curHold = wantPress;
                clean.push_back(TickInput{.tick = t, .isPress = wantPress, .isPlayer2 = p2});
            }
            i = j;
        }
        return clean;
    }

    std::string ReplayPathProvider::toGdrJson(
        std::vector<TickInput> const& inputs,
        std::string_view levelName,
        int32_t levelId,
        double framerate
    ) {
        std::vector<TickInput> sorted = inputs;
        std::stable_sort(sorted.begin(), sorted.end(), [](TickInput const& a, TickInput const& b) {
            if (a.tick != b.tick) return a.tick < b.tick;
            if (a.isPlayer2 != b.isPlayer2) return !a.isPlayer2 && b.isPlayer2;
            return a.isPress && !b.isPress;
        });

        const double fps = (std::isfinite(framerate) && framerate > 1.0) ? framerate : PHYSICS_TPS;
        std::string json;
        json.reserve(160 + sorted.size() * 48);
        json += "{\n";
        json += "  \"gameVersion\": 2.2091,\n";
        json += "  \"framerate\": " + std::to_string(fps) + ",\n";
        json += "  \"level\": {\n";
        json += "    \"id\": " + std::to_string(levelId) + ",\n";
        json += "    \"name\": \"" + escapeJsonString(levelName) + "\"\n";
        json += "  },\n";
        json += "  \"inputs\": [\n";
        for (size_t i = 0; i < sorted.size(); ++i) {
            auto const& inp = sorted[i];
            json += "    {\"frame\": ";
            json += std::to_string(inp.tick);
            json += ", \"btn\": 1, \"2p\": ";
            json += inp.isPlayer2 ? "true" : "false";
            json += ", \"down\": ";
            json += inp.isPress ? "true" : "false";
            json += (i + 1 < sorted.size()) ? "},\n" : "}\n";
        }
        json += "  ]\n";
        json += "}\n";
        return json;
    }

    ReplayPathProvider ReplayPathProvider::fromGdrJson(std::string_view jsonText, std::string* errorOut) {
        ReplayPathProvider provider;
        auto arr = findJsonArray(jsonText, "inputs");
        if (!arr.has_value()) {
            provider.m_parseOk = false;
            provider.m_parseError = "Missing 'inputs' array in GDR JSON";
            if (errorOut) *errorOut = provider.m_parseError;
            return provider;
        }
        double fps = parseJsonNumber(jsonText, "framerate").value_or(PHYSICS_TPS);
        parseInputArray(*arr, fps, provider.m_inputs);
        provider.m_parseOk = true;
        return provider;
    }

    ReplayPathProvider ReplayPathProvider::fromNandlOrFwcJson(std::string_view jsonText, std::string* errorOut) {
        ReplayPathProvider provider;
        auto arr = findJsonArray(jsonText, "actions");
        if (!arr.has_value()) {
            arr = findJsonArray(jsonText, "inputs");
        }
        if (!arr.has_value()) {
            provider.m_parseOk = false;
            provider.m_parseError = "Missing 'actions' or 'inputs' array in NaNDL/FWC JSON";
            if (errorOut) *errorOut = provider.m_parseError;
            return provider;
        }
        double fps = parseJsonNumber(jsonText, "tps")
            .value_or(parseJsonNumber(jsonText, "fps")
                .value_or(parseJsonNumber(jsonText, "framerate").value_or(PHYSICS_TPS)));
        parseInputArray(*arr, fps, provider.m_inputs);
        provider.m_parseOk = true;
        return provider;
    }

    PathResult ReplayPathProvider::computePath(
        LevelData const& level,
        ProgressCallback const& onProgress,
        std::atomic<bool> const* cancelFlag
    ) {
        PathResult result;
        result.usedMacroFallback = true;

        if (!m_parseOk) {
            result.error = m_parseError;
            result.confidence = "failed";
            return result;
        }

        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            result.cancelled = true;
            result.confidence = "cancelled";
            return result;
        }

        auto sim = PhysicsSim::simulatePath(level, m_inputs);
        result.progressReached = std::clamp(sim.maxX / std::max(1.f, level.levelEndX), 0.f, 1.f);
        result.solved = sim.survived && sim.reachedGoal;
        result.confidence = result.solved ? "macro" : "partial";
        result.inputs = m_inputs;
        if (onProgress) {
            onProgress(result.progressReached);
        }
        return result;
    }

} // namespace gdpp::core
