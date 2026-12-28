#include "PhysicsSim.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace gdpp::core {

    namespace {

        // GD 2.2091 core constants (60Hz-step scaled by STEP = 0.25 at 240 TPS).
        constexpr float GRAVITY_CUBE = 0.958199f;
        constexpr float JUMP_CUBE_NORMAL = 11.180032f;
        constexpr float JUMP_CUBE_MINI = 8.944f;
        constexpr float TERMINAL_CUBE = -15.0f;

        constexpr float GRAVITY_SHIP_NORMAL = 0.35f;
        constexpr float THRUST_SHIP_NORMAL = 0.40f;
        constexpr float GRAVITY_SHIP_MINI = 0.44f;
        constexpr float THRUST_SHIP_MINI = 0.50f;
        constexpr float SHIP_MAX_UP_NORMAL = 8.0f;
        constexpr float SHIP_MAX_DOWN_NORMAL = -6.4f;
        constexpr float SHIP_MAX_UP_MINI = 10.0f;
        constexpr float SHIP_MAX_DOWN_MINI = -8.0f;

        constexpr float GRAVITY_BALL = GRAVITY_CUBE * 0.6f;
        constexpr float KICK_BALL = 2.0f;
        constexpr float TERMINAL_BALL = -13.0f;

        constexpr float GRAVITY_UFO = GRAVITY_CUBE * 0.8f;
        constexpr float JUMP_UFO_NORMAL = 7.5f;
        constexpr float JUMP_UFO_MINI = 6.3f;
        constexpr float UFO_MAX_UP = 9.5f;
        constexpr float UFO_MAX_DOWN = -10.0f;

        constexpr float JUMP_ROBOT_NORMAL = 8.5f;
        constexpr float JUMP_ROBOT_MINI = 6.8f;
        constexpr float ROBOT_HOLD_ACCEL = 0.55f;
        constexpr uint16_t ROBOT_MAX_HOLD_TICKS = 58;

        constexpr float GRAVITY_SWING = GRAVITY_CUBE * 0.45f;
        constexpr float SWING_MAX_VEL = 8.5f;

        constexpr float PAD_YELLOW_IMPULSE = 15.8f;
        constexpr float PAD_PINK_IMPULSE = 11.2f;
        constexpr float PAD_RED_IMPULSE = 19.2f;

        constexpr float ORB_YELLOW_IMPULSE = 11.18f;
        constexpr float ORB_PINK_IMPULSE = 8.2f;
        constexpr float ORB_RED_IMPULSE = 14.8f;
        constexpr float ORB_BLACK_IMPULSE = -16.0f;

        constexpr float DEFAULT_MODE_CEILING_Y = 300.f;

        float playerOuterSize(SimState const& s) noexcept {
            if (s.mode == PlayerMode::Wave) {
                return s.isMini ? PhysicsSim::WAVE_SIZE_MINI : PhysicsSim::WAVE_SIZE_NORMAL;
            }
            return s.isMini ? PhysicsSim::OUTER_SIZE_MINI : PhysicsSim::OUTER_SIZE_NORMAL;
        }

        bool circleIntersectsAABB(float cx, float cy, float r, AABB const& box) noexcept {
            float closestX = std::clamp(cx, box.minX, box.maxX);
            float closestY = std::clamp(cy, box.minY, box.maxY);
            float dx = cx - closestX;
            float dy = cy - closestY;
            return (dx * dx + dy * dy) < (r * r);
        }

        float circleDistanceToAABB(float cx, float cy, float r, AABB const& box) noexcept {
            float closestX = std::clamp(cx, box.minX, box.maxX);
            float closestY = std::clamp(cy, box.minY, box.maxY);
            float dx = cx - closestX;
            float dy = cy - closestY;
            return std::sqrt(dx * dx + dy * dy) - r;
        }

        float aabbGap(AABB const& a, AABB const& b) noexcept {
            float dx = std::max({b.minX - a.maxX, a.minX - b.maxX, 0.f});
            float dy = std::max({b.minY - a.maxY, a.minY - b.maxY, 0.f});
            return std::sqrt(dx * dx + dy * dy);
        }

        bool obbIntersectsAABB(
            float cx, float cy, float w, float h, float rotDeg, AABB const& box
        ) noexcept {
            float normDeg = std::fmod(std::fabs(rotDeg), 90.f);
            if (normDeg < 1.f || normDeg > 89.f) {
                float rad = rotDeg * 0.01745329251994329577f;
                float cs = std::fabs(std::cos(rad));
                float sn = std::fabs(std::sin(rad));
                float ew = w * cs + h * sn;
                float eh = w * sn + h * cs;
                return box.intersects(AABB{cx - ew * 0.5f, cy - eh * 0.5f, cx + ew * 0.5f, cy + eh * 0.5f});
            }

            // General 2D SAT between rotated hazard OBB and axis-aligned player box.
            float rad = -rotDeg * 0.01745329251994329577f;
            float cs = std::cos(rad);
            float sn = std::sin(rad);
            float bcx = (box.minX + box.maxX) * 0.5f;
            float bcy = (box.minY + box.maxY) * 0.5f;
            float bhx = (box.maxX - box.minX) * 0.5f;
            float bhy = (box.maxY - box.minY) * 0.5f;
            float ohx = w * 0.5f;
            float ohy = h * 0.5f;
            float dx = bcx - cx;
            float dy = bcy - cy;

            // Axes: (1,0), (0,1), (cs,sn), (-sn,cs)
            auto separated = [&](float ax, float ay) noexcept {
                float dist = std::fabs(dx * ax + dy * ay);
                float rBox = bhx * std::fabs(ax) + bhy * std::fabs(ay);
                float rObb = ohx * std::fabs(cs * ax + sn * ay) + ohy * std::fabs(-sn * ax + cs * ay);
                return dist >= (rBox + rObb);
            };

            return !(separated(1.f, 0.f) || separated(0.f, 1.f) || separated(cs, sn) || separated(-sn, cs));
        }

        void applySpiderTeleport(SimState& state, LevelData const& level) noexcept {
            float half = playerOuterSize(state) * 0.5f;
            bool goingUp = !state.isUpsideDown; // Flips gravity direction.
            state.isUpsideDown = goingUp;
            float targetY = goingUp ? (level.ceilingY > 500.f ? DEFAULT_MODE_CEILING_Y - half : level.ceilingY - half)
                                    : (PhysicsSim::GROUND_Y + half);

            int32_t b0 = std::max(0, level.worldXToBucket(state.x - 20.f));
            int32_t b1 = std::min(level.maxBucketIndex(), level.worldXToBucket(state.x + 20.f));
            for (int32_t b = b0; b <= b1; ++b) {
                auto const* bucket = level.bucketAt(b);
                if (!bucket) continue;
                for (uint32_t idx : *bucket) {
                    auto const& obj = level.objects[idx];
                    if (obj.category != ObjectCategory::Solid) continue;
                    auto tr = level.evaluateObjectTransform(obj, state.x, state.timeSec);
                    if (!tr.enabled) continue;
                    AABB sbox = LevelData::computeObjectAABB(obj, obj.x + tr.dx, obj.y + tr.dy);
                    if (state.x + half <= sbox.minX || state.x - half >= sbox.maxX) continue;
                    if (goingUp && sbox.minY >= state.y) {
                        targetY = std::min(targetY, sbox.minY - half);
                    } else if (!goingUp && sbox.maxY <= state.y) {
                        targetY = std::max(targetY, sbox.maxY + half);
                    }
                }
            }

            state.y = targetY;
            state.vy = 0.f;
            state.isOnGround = true;
            state.jumpBuffered = false;
        }

        void applyPad(SimState& state, PadType pad, LevelData const& level) noexcept {
            float gravSign = state.isUpsideDown ? -1.f : 1.f;
            float miniScale = state.isMini ? 0.8f : 1.0f;
            switch (pad) {
                case PadType::Yellow:
                    state.vy = PAD_YELLOW_IMPULSE * miniScale * gravSign;
                    state.isOnGround = false;
                    break;
                case PadType::Pink:
                    state.vy = PAD_PINK_IMPULSE * miniScale * gravSign;
                    state.isOnGround = false;
                    break;
                case PadType::Red:
                    state.vy = PAD_RED_IMPULSE * miniScale * gravSign;
                    state.isOnGround = false;
                    break;
                case PadType::Blue:
                    state.isUpsideDown = !state.isUpsideDown;
                    state.vy = (state.isUpsideDown ? 4.5f : -4.5f);
                    state.isOnGround = false;
                    break;
                case PadType::Spider:
                    applySpiderTeleport(state, level);
                    break;
                default:
                    break;
            }
        }

        void applyOrb(SimState& state, OrbType orb, LevelData const& level) noexcept {
            float gravSign = state.isUpsideDown ? -1.f : 1.f;
            float miniScale = state.isMini ? 0.8f : 1.0f;
            state.jumpBuffered = false;
            switch (orb) {
                case OrbType::Yellow:
                    state.vy = ORB_YELLOW_IMPULSE * miniScale * gravSign;
                    state.isOnGround = false;
                    break;
                case OrbType::Pink:
                    state.vy = ORB_PINK_IMPULSE * miniScale * gravSign;
                    state.isOnGround = false;
                    break;
                case OrbType::Red:
                    state.vy = ORB_RED_IMPULSE * miniScale * gravSign;
                    state.isOnGround = false;
                    break;
                case OrbType::Blue:
                    state.isUpsideDown = !state.isUpsideDown;
                    state.vy = (state.isUpsideDown ? 5.2f : -5.2f);
                    state.isOnGround = false;
                    break;
                case OrbType::Green:
                    state.isUpsideDown = !state.isUpsideDown;
                    state.vy = (state.isUpsideDown ? -ORB_YELLOW_IMPULSE : ORB_YELLOW_IMPULSE) * miniScale;
                    state.isOnGround = false;
                    break;
                case OrbType::Black:
                    state.vy = ORB_BLACK_IMPULSE * gravSign;
                    state.isOnGround = false;
                    break;
                case OrbType::GreenDash:
                case OrbType::PinkDash:
                    state.isDashing = true;
                    state.dashDir = 0;
                    if (orb == OrbType::PinkDash) {
                        state.isUpsideDown = !state.isUpsideDown;
                    }
                    state.vy = 0.f;
                    state.isOnGround = false;
                    break;
                case OrbType::Spider:
                    applySpiderTeleport(state, level);
                    break;
                default:
                    break;
            }
        }

        void applyPortal(SimState& state, PortalType portal, float portalY) noexcept {
            switch (portal) {
                case PortalType::Cube:
                    state.mode = PlayerMode::Cube;
                    state.modeMinY = 0.f;
                    state.modeMaxY = 100000.f;
                    break;
                case PortalType::Ship:
                    state.mode = PlayerMode::Ship;
                    state.modeMinY = std::max(0.f, portalY - 165.f);
                    state.modeMaxY = portalY + 165.f;
                    break;
                case PortalType::Ball:
                    state.mode = PlayerMode::Ball;
                    state.modeMinY = std::max(0.f, portalY - 165.f);
                    state.modeMaxY = portalY + 165.f;
                    break;
                case PortalType::UFO:
                    state.mode = PlayerMode::UFO;
                    state.modeMinY = std::max(0.f, portalY - 165.f);
                    state.modeMaxY = portalY + 165.f;
                    break;
                case PortalType::Wave:
                    state.mode = PlayerMode::Wave;
                    state.modeMinY = std::max(0.f, portalY - 165.f);
                    state.modeMaxY = portalY + 165.f;
                    break;
                case PortalType::Robot:
                    state.mode = PlayerMode::Robot;
                    state.modeMinY = 0.f;
                    state.modeMaxY = 100000.f;
                    break;
                case PortalType::Spider:
                    state.mode = PlayerMode::Spider;
                    state.modeMinY = 0.f;
                    state.modeMaxY = 100000.f;
                    break;
                case PortalType::Swing:
                    state.mode = PlayerMode::Swing;
                    state.modeMinY = std::max(0.f, portalY - 165.f);
                    state.modeMaxY = portalY + 165.f;
                    break;
                case PortalType::GravityNormal: state.isUpsideDown = false; break;
                case PortalType::GravityFlipped: state.isUpsideDown = true; break;
                case PortalType::Mini: state.isMini = true; break;
                case PortalType::NormalSize: state.isMini = false; break;
                case PortalType::Speed05x: state.speedMult = 0.5f; break;
                case PortalType::Speed1x: state.speedMult = 1.0f; break;
                case PortalType::Speed2x: state.speedMult = 2.0f; break;
                case PortalType::Speed3x: state.speedMult = 3.0f; break;
                case PortalType::Speed4x: state.speedMult = 4.0f; break;
                default: break;
            }
        }

        float slopeSurfaceY(LevelObject const& obj, AABB const& box, float px) noexcept {
            float t = std::clamp((px - box.minX) / std::max(1e-3f, box.maxX - box.minX), 0.f, 1.f);
            bool ascending = (obj.slopeDir == 0 && !obj.flipX) || (obj.slopeDir == 1 && obj.flipX);
            if (ascending) {
                return box.minY + t * (box.maxY - box.minY);
            }
            return box.maxY - t * (box.maxY - box.minY);
        }

    } // namespace

    float PhysicsSim::horizontalSpeed(float speedMult) noexcept {
        if (speedMult <= 0.6f) return 251.16f;   // 0.5x Slow
        if (speedMult <= 1.4f) return 311.58f;   // 1.0x Normal
        if (speedMult <= 2.4f) return 387.425f;  // 2.0x Fast
        if (speedMult <= 3.4f) return 468.00f;   // 3.0x Faster
        return 576.00f;                          // 4.0x Fastest
    }

    AABB PhysicsSim::outerHitbox(SimState const& state) noexcept {
        float half = playerOuterSize(state) * 0.5f;
        return AABB{state.x - half, state.y - half, state.x + half, state.y + half};
    }

    AABB PhysicsSim::innerHitbox(SimState const& state) noexcept {
        float half = playerOuterSize(state) * INNER_RATIO * 0.5f;
        return AABB{state.x - half, state.y - half, state.x + half, state.y + half};
    }

    SimState PhysicsSim::makeInitialState(LevelData const& level) noexcept {
        SimState s;
        s.mode = level.header.startMode;
        s.speedMult = level.header.startSpeedMult;
        s.isMini = level.header.startMini;
        s.isUpsideDown = level.header.startFlipped;
        s.y = s.isUpsideDown ? (DEFAULT_MODE_CEILING_Y - playerOuterSize(s) * 0.5f)
                             : (GROUND_Y + playerOuterSize(s) * 0.5f);
        s.isOnGround = true;
        return s;
    }

    void PhysicsSim::step(SimState& state, LevelData const& level, bool holdButton) noexcept {
        if (state.isDead) {
            return;
        }

        const bool justPressed = holdButton && !state.wasHolding;
        const bool justReleased = !holdButton && state.wasHolding;
        if (justPressed) {
            state.jumpBuffered = true;
            state.holdTicks = 0;
        } else if (justReleased) {
            state.jumpBuffered = false;
            state.releaseTicks = 0;
        }
        if (holdButton) {
            state.holdTicks = static_cast<uint16_t>(std::min<uint32_t>(state.holdTicks + 1u, 65000u));
        } else {
            state.releaseTicks = static_cast<uint16_t>(std::min<uint32_t>(state.releaseTicks + 1u, 65000u));
        }

        if (state.isDashing && !holdButton) {
            state.isDashing = false;
        }

        const float prevY = state.y;
        const float dx = horizontalSpeed(state.speedMult) * DT;
        const float gravSign = state.isUpsideDown ? -1.f : 1.f;
        const float half = playerOuterSize(state) * 0.5f;

        state.x += dx;
        state.timeSec += static_cast<double>(DT);
        state.tick += 1u;

        // 1. Apply gamemode kinematics
        if (state.isDashing) {
            state.vy = 0.f;
        } else {
            switch (state.mode) {
                case PlayerMode::Cube: {
                    if (state.isOnGround && holdButton) {
                        state.vy = (state.isMini ? JUMP_CUBE_MINI : JUMP_CUBE_NORMAL) * gravSign;
                        state.isOnGround = false;
                        state.jumpBuffered = false;
                    }
                    state.vy -= GRAVITY_CUBE * STEP * gravSign;
                    if (!state.isUpsideDown) {
                        state.vy = std::max(state.vy, TERMINAL_CUBE);
                    } else {
                        state.vy = std::min(state.vy, -TERMINAL_CUBE);
                    }
                    state.y += state.vy * STEP;
                    break;
                }
                case PlayerMode::Ship: {
                    float g = state.isMini ? GRAVITY_SHIP_MINI : GRAVITY_SHIP_NORMAL;
                    float t = state.isMini ? THRUST_SHIP_MINI : THRUST_SHIP_NORMAL;
                    float accel = holdButton ? t : -g;
                    state.vy += accel * STEP * gravSign;
                    float minV = state.isMini ? SHIP_MAX_DOWN_MINI : SHIP_MAX_DOWN_NORMAL;
                    float maxV = state.isMini ? SHIP_MAX_UP_MINI : SHIP_MAX_UP_NORMAL;
                    if (!state.isUpsideDown) {
                        state.vy = std::clamp(state.vy, minV, maxV);
                    } else {
                        state.vy = std::clamp(state.vy, -maxV, -minV);
                    }
                    state.y += state.vy * STEP;
                    state.isOnGround = false;
                    break;
                }
                case PlayerMode::Ball: {
                    if (state.isOnGround && (justPressed || state.jumpBuffered)) {
                        state.isUpsideDown = !state.isUpsideDown;
                        state.vy = KICK_BALL * (state.isUpsideDown ? 1.f : -1.f);
                        state.isOnGround = false;
                        state.jumpBuffered = false;
                    }
                    float gSign = state.isUpsideDown ? -1.f : 1.f;
                    state.vy -= GRAVITY_BALL * STEP * gSign;
                    if (!state.isUpsideDown) {
                        state.vy = std::max(state.vy, TERMINAL_BALL);
                    } else {
                        state.vy = std::min(state.vy, -TERMINAL_BALL);
                    }
                    state.y += state.vy * STEP;
                    break;
                }
                case PlayerMode::UFO: {
                    if (justPressed) {
                        state.vy = (state.isMini ? JUMP_UFO_MINI : JUMP_UFO_NORMAL) * gravSign;
                        state.isOnGround = false;
                        state.jumpBuffered = false;
                    }
                    state.vy -= GRAVITY_UFO * STEP * gravSign;
                    if (!state.isUpsideDown) {
                        state.vy = std::clamp(state.vy, UFO_MAX_DOWN, UFO_MAX_UP);
                    } else {
                        state.vy = std::clamp(state.vy, -UFO_MAX_UP, -UFO_MAX_DOWN);
                    }
                    state.y += state.vy * STEP;
                    break;
                }
                case PlayerMode::Wave: {
                    float slope = state.isMini ? 2.0f : 1.0f;
                    float dir = holdButton ? 1.f : -1.f;
                    state.y += dir * slope * dx * gravSign;
                    state.vy = dir * slope * (dx / STEP) * gravSign;
                    state.isOnGround = false;
                    break;
                }
                case PlayerMode::Robot: {
                    if (state.isOnGround && (justPressed || holdButton)) {
                        state.vy = (state.isMini ? JUMP_ROBOT_MINI : JUMP_ROBOT_NORMAL) * gravSign;
                        state.isOnGround = false;
                        state.jumpBuffered = false;
                        state.robotHoldTicks = 1;
                    } else if (holdButton && state.robotHoldTicks > 0 && state.robotHoldTicks < ROBOT_MAX_HOLD_TICKS) {
                        state.vy += ROBOT_HOLD_ACCEL * STEP * gravSign;
                        state.robotHoldTicks++;
                    } else {
                        state.robotHoldTicks = 0;
                    }
                    state.vy -= GRAVITY_CUBE * STEP * gravSign;
                    if (!state.isUpsideDown) {
                        state.vy = std::max(state.vy, TERMINAL_CUBE);
                    } else {
                        state.vy = std::min(state.vy, -TERMINAL_CUBE);
                    }
                    state.y += state.vy * STEP;
                    break;
                }
                case PlayerMode::Spider: {
                    if (state.isOnGround && (justPressed || state.jumpBuffered)) {
                        applySpiderTeleport(state, level);
                    } else {
                        state.vy -= GRAVITY_CUBE * STEP * gravSign;
                        if (!state.isUpsideDown) {
                            state.vy = std::max(state.vy, TERMINAL_CUBE);
                        } else {
                            state.vy = std::min(state.vy, -TERMINAL_CUBE);
                        }
                        state.y += state.vy * STEP;
                    }
                    break;
                }
                case PlayerMode::Swing: {
                    if (justPressed) {
                        state.isUpsideDown = !state.isUpsideDown;
                        state.jumpBuffered = false;
                    }
                    float gSign = state.isUpsideDown ? -1.f : 1.f;
                    state.vy -= GRAVITY_SWING * STEP * gSign;
                    state.vy = std::clamp(state.vy, -SWING_MAX_VEL, SWING_MAX_VEL);
                    state.y += state.vy * STEP;
                    state.isOnGround = false;
                    break;
                }
            }
        }

        // 2. Ground & mode-ceiling bounds
        const float newHalf = playerOuterSize(state) * 0.5f;
        const bool isFlyingMode = (state.mode == PlayerMode::Ship || state.mode == PlayerMode::UFO ||
                                   state.mode == PlayerMode::Wave || state.mode == PlayerMode::Ball ||
                                   state.mode == PlayerMode::Swing);
        bool landed = false;

        const float activeFloorY = isFlyingMode ? std::max(GROUND_Y, state.modeMinY) : GROUND_Y;
        if (state.y - newHalf <= activeFloorY) {
            state.y = activeFloorY + newHalf;
            if ((!state.isUpsideDown && state.vy <= 0.f) || (state.isUpsideDown && isFlyingMode)) {
                state.vy = 0.f;
                landed = !state.isUpsideDown || state.mode == PlayerMode::Ball || state.mode == PlayerMode::Spider;
            }
            if (state.isUpsideDown && !isFlyingMode) {
                state.isDead = true;
            }
        }

        const float portalCeil = (state.modeMaxY < 50000.f) ? state.modeMaxY : DEFAULT_MODE_CEILING_Y;
        const float activeCeilY = isFlyingMode ? std::min(level.ceilingY, portalCeil) : level.ceilingY;
        if (state.y + newHalf >= activeCeilY) {
            state.y = activeCeilY - newHalf;
            if (state.vy > 0.f) {
                state.vy = 0.f;
            }
            if (state.isUpsideDown && (state.mode == PlayerMode::Ball || state.mode == PlayerMode::Spider ||
                                       state.mode == PlayerMode::Cube || state.mode == PlayerMode::Robot)) {
                landed = true;
            }
        }

        // 3. Collision detection against spatial buckets (Yellow/Red/Blue rules)
        state.isOnGround = landed;
        AABB outer = outerHitbox(state);
        AABB inner = innerHitbox(state);
        const float prevBottom = prevY - half;
        const float prevTop = prevY + half;

        int32_t b0 = std::max(0, level.worldXToBucket(outer.minX - 40.f));
        int32_t b1 = std::min(level.maxBucketIndex(), level.worldXToBucket(outer.maxX + 40.f));

        for (int32_t b = b0; b <= b1 && !state.isDead; ++b) {
            auto const* bucket = level.bucketAt(b);
            if (!bucket) continue;

            for (uint32_t idx : *bucket) {
                auto const& obj = level.objects[idx];
                auto tr = level.evaluateObjectTransform(obj, state.x, state.timeSec);
                if (!tr.enabled) continue;

                const float ox = obj.x + tr.dx;
                const float oy = obj.y + tr.dy;

                switch (obj.category) {
                    case ObjectCategory::Solid: {
                        AABB sbox = LevelData::computeObjectAABB(obj, ox, oy);
                        if (!outer.intersects(sbox)) break;

                        if (state.mode == PlayerMode::Wave) {
                            if (!obj.isPassable) {
                                state.isDead = true;
                            }
                            break;
                        }

                        // Blue outer landing/surface resolution
                        bool landedTop = (!state.isUpsideDown && prevBottom >= sbox.maxY - 8.f && state.vy <= 0.f);
                        bool landedBottom = (state.isUpsideDown && prevTop <= sbox.minY + 8.f && state.vy >= 0.f);
                        if (landedTop) {
                            state.y = sbox.maxY + newHalf;
                            state.vy = 0.f;
                            state.isOnGround = true;
                            outer = outerHitbox(state);
                            inner = innerHitbox(state);
                            break;
                        }
                        if (landedBottom) {
                            state.y = sbox.minY - newHalf;
                            state.vy = 0.f;
                            state.isOnGround = true;
                            outer = outerHitbox(state);
                            inner = innerHitbox(state);
                            break;
                        }

                        // Ceiling bump (passable if outer-only grazing head on non-upside-down modes)
                        if (!state.isUpsideDown && prevTop <= sbox.minY + 6.f && state.vy > 0.f && isFlyingMode) {
                            state.y = sbox.minY - newHalf;
                            state.vy = 0.f;
                            outer = outerHitbox(state);
                            inner = innerHitbox(state);
                            break;
                        }

                        // Yellow inner player hitbox touching Red inner solid death hitbox = Death.
                        if (!obj.isPassable && inner.intersects(sbox)) {
                            state.isDead = true;
                        }
                        break;
                    }
                    case ObjectCategory::Hazard: {
                        if (obj.circleRadius > 0.f) {
                            float rad = obj.circleRadius * std::max(obj.scaleX, obj.scaleY);
                            if (circleIntersectsAABB(ox, oy, rad, outer)) {
                                state.isDead = true;
                            }
                        } else {
                            float w = obj.hitboxW * obj.scaleX;
                            float h = obj.hitboxH * obj.scaleY;
                            float rad = obj.rotationDeg * 0.01745329251994329577f;
                            float cs = std::cos(rad);
                            float sn = std::sin(rad);
                            float offX = obj.hitboxOffsetX * obj.scaleX;
                            float offY = obj.hitboxOffsetY * obj.scaleY;
                            float cx = ox + (offX * cs + offY * sn) * (obj.flipX ? -1.f : 1.f);
                            float cy = oy + (-offX * sn + offY * cs) * (obj.flipY ? -1.f : 1.f);
                            if (obbIntersectsAABB(cx, cy, w, h, obj.rotationDeg, outer)) {
                                state.isDead = true;
                            }
                        }
                        break;
                    }
                    case ObjectCategory::Slope: {
                        AABB sbox = LevelData::computeObjectAABB(obj, ox, oy);
                        if (!outer.intersects(sbox)) break;
                        float surfY = slopeSurfaceY(obj, sbox, state.x);
                        if (state.y - newHalf < surfY && prevBottom >= surfY - 12.f) {
                            state.y = surfY + newHalf;
                            state.vy = std::max(0.f, state.vy);
                            state.isOnGround = true;
                            outer = outerHitbox(state);
                            inner = innerHitbox(state);
                        }
                        break;
                    }
                    case ObjectCategory::Pad: {
                        if (state.hasUsedObject(obj.index)) break;
                        AABB pbox = LevelData::computeObjectAABB(obj, ox, oy);
                        if (outer.intersects(pbox)) {
                            state.markObjectUsed(obj.index);
                            applyPad(state, obj.padType, level);
                        }
                        break;
                    }
                    case ObjectCategory::Orb: {
                        if (state.hasUsedObject(obj.index)) break;
                        float r = obj.circleRadius * std::max(obj.scaleX, obj.scaleY);
                        if ((justPressed || state.jumpBuffered) && circleIntersectsAABB(ox, oy, r, outer)) {
                            state.markObjectUsed(obj.index);
                            applyOrb(state, obj.orbType, level);
                        }
                        break;
                    }
                    case ObjectCategory::Portal: {
                        if (state.hasUsedObject(obj.index)) break;
                        AABB pbox = LevelData::computeObjectAABB(obj, ox, oy);
                        if (outer.intersects(pbox)) {
                            state.markObjectUsed(obj.index);
                            applyPortal(state, obj.portalType, oy);
                        }
                        break;
                    }
                    default:
                        break;
                }
            }
        }

        state.wasHolding = holdButton;
    }

    float PhysicsSim::minHazardClearance(SimState const& state, LevelData const& level) noexcept {
        AABB outer = outerHitbox(state);
        float minDist = 120.f;

        int32_t b0 = std::max(0, level.worldXToBucket(outer.minX - 60.f));
        int32_t b1 = std::min(level.maxBucketIndex(), level.worldXToBucket(outer.maxX + 60.f));

        for (int32_t b = b0; b <= b1; ++b) {
            auto const* bucket = level.bucketAt(b);
            if (!bucket) continue;
            for (uint32_t idx : *bucket) {
                auto const& obj = level.objects[idx];
                if (obj.category != ObjectCategory::Hazard) continue;
                auto tr = level.evaluateObjectTransform(obj, state.x, state.timeSec);
                if (!tr.enabled) continue;
                float ox = obj.x + tr.dx;
                float oy = obj.y + tr.dy;
                float d = (obj.circleRadius > 0.f)
                    ? circleDistanceToAABB(ox, oy, obj.circleRadius * std::max(obj.scaleX, obj.scaleY), outer)
                    : aabbGap(outer, LevelData::computeObjectAABB(obj, ox, oy));
                minDist = std::min(minDist, d);
            }
        }

        return std::max(0.f, minDist);
    }

    bool PhysicsSim::hasUpcomingInteractive(LevelData const& level, float minX, float maxX) noexcept {
        int32_t b0 = std::max(0, level.worldXToBucket(minX));
        int32_t b1 = std::min(level.maxBucketIndex(), level.worldXToBucket(maxX));
        for (int32_t b = b0; b <= b1; ++b) {
            auto const* bucket = level.bucketAt(b);
            if (!bucket) continue;
            for (uint32_t idx : *bucket) {
                auto cat = level.objects[idx].category;
                if (cat == ObjectCategory::Hazard || cat == ObjectCategory::Orb ||
                    cat == ObjectCategory::Pad || cat == ObjectCategory::Portal ||
                    cat == ObjectCategory::Solid) {
                    return true;
                }
            }
        }
        return false;
    }

    PathSimSummary PhysicsSim::simulatePath(
        LevelData const& level,
        std::vector<TickInput> const& inputs,
        uint32_t maxTicks
    ) {
        PathSimSummary summary;
        SimState state = makeInitialState(level);
        if (maxTicks == 0) {
            maxTicks = static_cast<uint32_t>(std::ceil(level.levelEndX / (horizontalSpeed(0.5f) * DT))) + 240u;
        }

        size_t inputIdx = 0;
        bool holding = false;

        for (uint32_t t = 0; t < maxTicks; ++t) {
            while (inputIdx < inputs.size() && inputs[inputIdx].tick <= state.tick) {
                if (!inputs[inputIdx].isPlayer2) {
                    holding = inputs[inputIdx].isPress;
                }
                ++inputIdx;
            }

            step(state, level, holding);
            summary.ticksSimulated = state.tick;
            summary.maxX = std::max(summary.maxX, state.x);

            if (state.isDead) {
                summary.survived = false;
                summary.deathTick = state.tick;
                return summary;
            }

            if (state.x >= level.levelEndX) {
                summary.reachedGoal = true;
                return summary;
            }
        }

        return summary;
    }

} // namespace gdpp::core
