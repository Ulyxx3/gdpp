#include "TrajectoryPreview.hpp"
#include "PathProvider.hpp"
#include "PhysicsSim.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace gdpp::core {

    namespace {
        [[nodiscard]] bool circleIntersectsAABB(float cx, float cy, float r, AABB const& box) noexcept {
            float closestX = std::clamp(cx, box.minX, box.maxX);
            float closestY = std::clamp(cy, box.minY, box.maxY);
            float dx = cx - closestX;
            float dy = cy - closestY;
            return (dx * dx + dy * dy) < (r * r);
        }

        [[nodiscard]] bool pointInQuadOrBox(
            float px,
            float py,
            std::array<float, 8> const& poly,
            uint8_t count
        ) noexcept {
            if (count < 3) return false;
            bool inside = false;
            for (uint8_t i = 0, j = static_cast<uint8_t>(count - 1); i < count; j = i++) {
                const float xi = poly[i * 2];
                const float yi = poly[i * 2 + 1];
                const float xj = poly[j * 2];
                const float yj = poly[j * 2 + 1];
                const bool intersect = ((yi > py) != (yj > py)) &&
                    (px < (xj - xi) * (py - yi) / (std::fabs(yj - yi) < 1e-6f ? 1e-6f : (yj - yi)) + xi);
                if (intersect) inside = !inside;
            }
            return inside;
        }

        [[nodiscard]] int32_t checkSnapshotHazardHit(
            SimState const& state,
            std::vector<VisualHitbox> const& hitboxes
        ) noexcept {
            const AABB outer = PhysicsSim::outerHitbox(state);
            const AABB inner = PhysicsSim::innerHitbox(state);
            for (auto const& hb : hitboxes) {
                // Cheap X reject first
                if (hb.maxX < outer.minX - 2.f || hb.minX > outer.maxX + 2.f) {
                    continue;
                }
                if (hb.maxY < outer.minY - 2.f || hb.minY > outer.maxY + 2.f) {
                    continue;
                }
                switch (hb.kind) {
                    case VisualHitboxKind::HazardRect: {
                        AABB r{hb.minX, hb.minY, hb.maxX, hb.maxY};
                        if (outer.intersects(r)) {
                            return hb.objectId;
                        }
                        break;
                    }
                    case VisualHitboxKind::HazardCircle: {
                        if (hb.radius > 0.f && circleIntersectsAABB(hb.cx, hb.cy, hb.radius, outer)) {
                            return hb.objectId;
                        }
                        break;
                    }
                    case VisualHitboxKind::HazardOBB: {
                        if (hb.polyCount >= 3) {
                            const float cx = (outer.minX + outer.maxX) * 0.5f;
                            const float cy = (outer.minY + outer.maxY) * 0.5f;
                            if (pointInQuadOrBox(cx, cy, hb.poly, hb.polyCount) ||
                                pointInQuadOrBox(outer.minX, outer.minY, hb.poly, hb.polyCount) ||
                                pointInQuadOrBox(outer.maxX, outer.minY, hb.poly, hb.polyCount) ||
                                pointInQuadOrBox(outer.maxX, outer.maxY, hb.poly, hb.polyCount) ||
                                pointInQuadOrBox(outer.minX, outer.maxY, hb.poly, hb.polyCount)) {
                                return hb.objectId;
                            }
                        } else {
                            AABB r{hb.minX, hb.minY, hb.maxX, hb.maxY};
                            if (outer.intersects(r)) {
                                return hb.objectId;
                            }
                        }
                        break;
                    }
                    case VisualHitboxKind::Solid: {
                        AABB r{hb.minX, hb.minY, hb.maxX, hb.maxY};
                        if (inner.intersects(r)) {
                            return hb.objectId;
                        }
                        break;
                    }
                    default:
                        break;
                }
            }
            return -1;
        }

        [[nodiscard]] TrajectorySample sampleFromSimState(SimState const& s, bool holding) noexcept {
            TrajectorySample out;
            out.tick = s.tick;
            out.x = s.x;
            out.y = s.y;
            out.vy = s.vy;
            out.mode = s.mode;
            out.speedMult = s.speedMult;
            out.isUpsideDown = s.isUpsideDown;
            out.isMini = s.isMini;
            out.isHolding = holding;
            out.alive = !s.isDead;
            return out;
        }

        [[nodiscard]] bool isButtonDownAt(std::vector<TickInput> const& inputs, uint32_t tick) noexcept {
            bool held = false;
            for (auto const& inp : inputs) {
                if (inp.tick > tick) break;
                if (!inp.isPlayer2) {
                    held = inp.isPress;
                }
            }
            return held;
        }
    } // namespace

    PreviewTrajectoryResult simulatePreviewFromEdit(
        LevelData const& level,
        LevelVisualSnapshot const* snapshot,
        std::vector<TickInput> const& editedInputs,
        uint32_t editTick,
        uint32_t horizonTicks
    ) {
        PreviewTrajectoryResult res;
        auto inputs = sanitizeTickInputs(editedInputs);
        SimState state = PhysicsSim::makeInitialState(level);

        const TrajectorySample* anchor = nullptr;
        if (snapshot != nullptr && !snapshot->trajectory.empty() && editTick > 0u) {
            for (auto const& s : snapshot->trajectory) {
                if (s.tick < editTick) {
                    res.samples.push_back(s);
                    anchor = &s;
                } else {
                    break;
                }
            }
        }

        if (anchor != nullptr) {
            state.tick = anchor->tick;
            state.timeSec = static_cast<double>(anchor->tick) * static_cast<double>(PhysicsSim::DT);
            state.x = anchor->x;
            state.y = anchor->y;
            state.vy = anchor->vy;
            state.mode = anchor->mode;
            state.speedMult = anchor->speedMult > 0.f ? anchor->speedMult : 1.f;
            state.isUpsideDown = anchor->isUpsideDown;
            state.isMini = anchor->isMini;
            state.isOnGround = std::fabs(anchor->vy) < 1e-3f;
            state.wasHolding = isButtonDownAt(inputs, anchor->tick);
        }

        size_t inputIdx = 0;
        while (inputIdx < inputs.size() && inputs[inputIdx].tick <= state.tick) {
            ++inputIdx;
        }
        bool holding = isButtonDownAt(inputs, state.tick);

        // If we had no snapshot anchor before editTick, fast-forward cleanly from 0 using PhysicsSim.
        const uint32_t startSimTick = state.tick;
        const uint32_t endTick = editTick + horizonTicks;
        const float goalX = (snapshot && snapshot->levelEndX > 0.f)
            ? snapshot->levelEndX
            : (level.levelEndX > 0.f ? level.levelEndX : 1e9f);

        // Record starting sample if list empty
        if (res.samples.empty()) {
            res.samples.push_back(sampleFromSimState(state, holding));
        }

        const bool useSnapshotHazards = (snapshot != nullptr && !snapshot->hitboxes.empty());

        while (state.tick < endTick) {
            while (inputIdx < inputs.size() && inputs[inputIdx].tick <= state.tick) {
                if (!inputs[inputIdx].isPlayer2) {
                    holding = inputs[inputIdx].isPress;
                }
                ++inputIdx;
            }

            PhysicsSim::step(state, level, holding);

            // Overlay check against real-engine captured hazard hitboxes (catches trigger-moved hazards)
            if (!state.isDead && useSnapshotHazards && level.objects.empty()) {
                int32_t hitId = checkSnapshotHazardHit(state, snapshot->hitboxes);
                if (hitId >= 0) {
                    state.isDead = true;
                    res.killedByObjectId = hitId;
                }
            }

            if (state.isDead) {
                res.died = true;
                res.deathTick = state.tick;
                res.deathX = state.x;
                res.deathY = state.y;
                res.samples.push_back(sampleFromSimState(state, holding));
                break;
            }

            if (state.tick == startSimTick + 1u || (state.tick % 2u) == 0u || state.x >= goalX) {
                res.samples.push_back(sampleFromSimState(state, holding));
            }

            if (state.x >= goalX) {
                break;
            }
        }

        return res;
    }

    LevelVisualSnapshot buildVisualSnapshotFromLevelData(
        LevelData const& level,
        std::vector<TickInput> const& inputs,
        int32_t levelId,
        int32_t levelVersion,
        uint32_t maxTicks
    ) {
        LevelVisualSnapshot snap;
        snap.levelId = levelId;
        snap.levelVersion = levelVersion;
        snap.levelEndX = level.levelEndX;
        snap.hitboxes.reserve(level.objects.size());

        for (auto const& obj : level.objects) {
            if (obj.category == ObjectCategory::Decoration || obj.category == ObjectCategory::Trigger) {
                continue;
            }
            VisualHitbox hb;
            hb.objectId = obj.id;
            const AABB box = LevelData::computeObjectAABB(obj, obj.x, obj.y);
            hb.minX = box.minX;
            hb.minY = box.minY;
            hb.maxX = box.maxX;
            hb.maxY = box.maxY;
            hb.cx = obj.x;
            hb.cy = obj.y;

            switch (obj.category) {
                case ObjectCategory::Solid:
                    hb.kind = obj.isPassable ? VisualHitboxKind::Passable : VisualHitboxKind::Solid;
                    break;
                case ObjectCategory::Hazard:
                    if (obj.circleRadius > 0.f) {
                        hb.kind = VisualHitboxKind::HazardCircle;
                        hb.radius = obj.circleRadius * std::max(obj.scaleX, obj.scaleY);
                        hb.minX = hb.cx - hb.radius;
                        hb.maxX = hb.cx + hb.radius;
                        hb.minY = hb.cy - hb.radius;
                        hb.maxY = hb.cy + hb.radius;
                    } else {
                        hb.kind = VisualHitboxKind::HazardRect;
                    }
                    break;
                case ObjectCategory::Slope: {
                    hb.kind = VisualHitboxKind::Slope;
                    hb.subType = obj.slopeDir;
                    hb.polyCount = 3;
                    float x0 = box.minX, y0 = box.minY;
                    float x1 = box.maxX, y1 = box.maxY;
                    // Default ascending triangle matching PhysicsSim
                    if (obj.slopeDir == 0 || obj.slopeDir == 2) {
                        hb.poly = {x0, y0, x1, y0, x1, y1, 0.f, 0.f};
                    } else {
                        hb.poly = {x0, y0, x0, y1, x1, y0, 0.f, 0.f};
                    }
                    break;
                }
                case ObjectCategory::Orb:
                    hb.kind = VisualHitboxKind::Orb;
                    hb.subType = static_cast<uint8_t>(obj.orbType);
                    hb.radius = obj.circleRadius > 0.f ? obj.circleRadius * std::max(obj.scaleX, obj.scaleY) : 18.f;
                    hb.minX = hb.cx - hb.radius;
                    hb.maxX = hb.cx + hb.radius;
                    hb.minY = hb.cy - hb.radius;
                    hb.maxY = hb.cy + hb.radius;
                    break;
                case ObjectCategory::Pad:
                    hb.kind = VisualHitboxKind::Pad;
                    hb.subType = static_cast<uint8_t>(obj.padType);
                    break;
                case ObjectCategory::Portal:
                    hb.kind = VisualHitboxKind::Portal;
                    hb.subType = static_cast<uint8_t>(obj.portalType);
                    break;
                default:
                    continue;
            }
            snap.hitboxes.push_back(hb);
        }

        const uint32_t horizon = maxTicks > 0
            ? maxTicks
            : static_cast<uint32_t>(std::ceil(
                std::max(300.f, level.levelEndX) / (PhysicsSim::horizontalSpeed(0.5f) * PhysicsSim::DT)
            )) + 120u;

        auto prev = simulatePreviewFromEdit(level, nullptr, inputs, 0u, std::min<uint32_t>(horizon, 30000u));
        snap.trajectory = std::move(prev.samples);
        return snap;
    }

} // namespace gdpp::core
