#pragma once

#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/PlayerObject.hpp>
#include <Geode/binding/PlayLayer.hpp>

#include <array>
#include <cstddef>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gdpp::hooks {

    /// @brief Lightweight GD 2.2091 checkpoint physics snapshot adapted from `eclipse_ulyx`'s
    /// `GameCheckpoint.hpp` so Bot recording/playback stays frame-exact across Practice Mode checkpoints.
    class BotPlayLayerCheckpoint {
    public:
        BotPlayLayerCheckpoint() = default;

        explicit BotPlayLayerCheckpoint(PlayLayer* playLayer) {
            if (!playLayer) return;
            m_player1CollisionBlock = playLayer->m_player1CollisionBlock;
            m_player2CollisionBlock = playLayer->m_player2CollisionBlock;
            m_extraDelta = playLayer->m_extraDelta;
            m_unk32d0 = playLayer->m_unk32d0;
            m_unk32ec = playLayer->m_unk32ec;
            m_currentStep = playLayer->m_currentStep;
            m_unk3380 = playLayer->m_unk3380;

#ifndef GEODE_IS_ANDROID
            auto const& srcPhysics = playLayer->m_gameState.m_gameObjectPhysics;
            m_gameObjectPhysics.reserve(srcPhysics.size());
            for (auto const& [id, physics] : srcPhysics) {
                RawGameObjectPhysics raw{};
                std::memcpy(raw.bytes.data(), static_cast<void const*>(&physics), sizeof(GameObjectPhysics));
                m_gameObjectPhysics.emplace(id, raw);
            }
#endif
        }

        void apply(PlayLayer* playLayer) const {
            if (!playLayer) return;
            playLayer->m_player1CollisionBlock = m_player1CollisionBlock;
            playLayer->m_player2CollisionBlock = m_player2CollisionBlock;
            playLayer->m_extraDelta = m_extraDelta;
            playLayer->m_unk32d0 = m_unk32d0;
            playLayer->m_unk32ec = m_unk32ec;
            playLayer->m_currentStep = m_currentStep;
            playLayer->m_unk3380 = m_unk3380;

#ifndef GEODE_IS_ANDROID
            auto& dstPhysics = playLayer->m_gameState.m_gameObjectPhysics;
            dstPhysics.clear();
            dstPhysics.reserve(m_gameObjectPhysics.size());
            for (auto const& [id, raw] : m_gameObjectPhysics) {
                auto& dst = dstPhysics[id];
                std::memcpy(static_cast<void*>(&dst), raw.bytes.data(), sizeof(GameObjectPhysics));
            }
#endif
        }

    private:
        GameObject* m_player1CollisionBlock = nullptr;
        GameObject* m_player2CollisionBlock = nullptr;
        double m_extraDelta = 0.0;
        int m_unk32d0 = 0;
        int m_unk32ec = 0;
        int m_currentStep = 0;
        float m_unk3380 = 0.f;

#ifndef GEODE_IS_ANDROID
        struct RawGameObjectPhysics {
            alignas(GameObjectPhysics) std::array<std::byte, sizeof(GameObjectPhysics)> bytes{};
        };
        std::unordered_map<int, RawGameObjectPhysics> m_gameObjectPhysics;
#endif
    };

    class BotPlayerCheckpoint {
    public:
        BotPlayerCheckpoint() = default;

        explicit BotPlayerCheckpoint(PlayerObject* player) {
            if (!player) return;
            m_position = player->m_position;
            m_positionX = player->m_positionX;
            m_positionY = player->m_positionY;
            m_unmodifiedPositionX = player->m_unmodifiedPositionX;
            m_unmodifiedPositionY = player->m_unmodifiedPositionY;
            m_rotation = player->getRotation();

            m_yVelocity = player->m_yVelocity;
            m_fallSpeed = player->m_fallSpeed;
            m_gravity = player->m_gravity;
            m_gravityMod = player->m_gravityMod;
            m_yVelocityBeforeSlope = player->m_yVelocityBeforeSlope;
            m_yVelocityRelated = player->m_yVelocityRelated;
            m_groundYVelocity = player->m_groundYVelocity;
            m_playerSpeed = player->m_playerSpeed;
            m_vehicleSize = player->m_vehicleSize;
            m_speedMultiplier = player->m_speedMultiplier;
            m_accelerationOrSpeed = player->m_accelerationOrSpeed;
            m_platformerXVelocity = player->m_platformerXVelocity;

            m_isShip = player->m_isShip;
            m_isBird = player->m_isBird;
            m_isBall = player->m_isBall;
            m_isDart = player->m_isDart;
            m_isRobot = player->m_isRobot;
            m_isSpider = player->m_isSpider;
            m_isSwing = player->m_isSwing;
            m_isUpsideDown = player->m_isUpsideDown;
            m_isOnGround = player->m_isOnGround;
            m_isOnGround2 = player->m_isOnGround2;
            m_isOnGround3 = player->m_isOnGround3;
            m_isOnGround4 = player->m_isOnGround4;
            m_isGoingLeft = player->m_isGoingLeft;
            m_isSideways = player->m_isSideways;
            m_isDashing = player->m_isDashing;
            m_dashX = player->m_dashX;
            m_dashY = player->m_dashY;
            m_dashAngle = player->m_dashAngle;
            m_dashStartTime = player->m_dashStartTime;
            m_isOnSlope = player->m_isOnSlope;
            m_wasOnSlope = player->m_wasOnSlope;
            m_slopeAngle = player->m_slopeAngle;
            m_slopeVelocity = player->m_slopeVelocity;
            m_slopeStartTime = player->m_slopeStartTime;
            m_slopeEndTime = player->m_slopeEndTime;
            m_isCollidingWithSlope = player->m_isCollidingWithSlope;
            m_currentSlope = player->m_currentSlope;
            m_currentSlope2 = player->m_currentSlope2;
            m_currentPotentialSlope = player->m_currentPotentialSlope;
            m_currentSlopeYVelocity = player->m_currentSlopeYVelocity;

            m_lastCollisionBottom = player->m_lastCollisionBottom;
            m_lastCollisionTop = player->m_lastCollisionTop;
            m_lastCollisionLeft = player->m_lastCollisionLeft;
            m_lastCollisionRight = player->m_lastCollisionRight;
            m_collidedObject = player->m_collidedObject;
            m_lastGroundObject = player->m_lastGroundObject;
            m_preLastGroundObject = player->m_preLastGroundObject;
            m_stateRingJump = player->m_stateRingJump;
            m_wasJumpBuffered = player->m_wasJumpBuffered;
            m_wasRobotJump = player->m_wasRobotJump;
            m_stateJumpBuffered = player->m_stateJumpBuffered;
            m_stateRingJump2 = player->m_stateRingJump2;
            m_touchedRing = player->m_touchedRing;
            m_touchedCustomRing = player->m_touchedCustomRing;
            m_touchedGravityPortal = player->m_touchedGravityPortal;
            m_touchedPad = player->m_touchedPad;
            m_lastJumpTime = player->m_lastJumpTime;
            m_lastFlipTime = player->m_lastFlipTime;
            m_lastSpiderFlipTime = player->m_lastSpiderFlipTime;
            m_lastLandTime = player->m_lastLandTime;
            m_lastActivatedPortal = player->m_lastActivatedPortal;
            m_lastGroundedPos = player->m_lastGroundedPos;
            m_rotationSpeed = player->m_rotationSpeed;
            m_rotateSpeed = player->m_rotateSpeed;
            m_isRotating = player->m_isRotating;
            m_fixGravityBug = player->m_fixGravityBug;
            m_reverseSync = player->m_reverseSync;
            m_maybeIsFalling = player->m_maybeIsFalling;
            m_stateOnGround = player->m_stateOnGround;
            m_stateNoAutoJump = player->m_stateNoAutoJump;
            m_stateDartSlide = player->m_stateDartSlide;
            m_stateHitHead = player->m_stateHitHead;
            m_stateFlipGravity = player->m_stateFlipGravity;
            m_stateForce = player->m_stateForce;
            m_stateForceVector = player->m_stateForceVector;
            m_affectedByForces = player->m_affectedByForces;
            m_fixRobotJump = player->m_fixRobotJump;

#ifndef GEODE_IS_ANDROID
            m_usedRings = player->m_usedRings;
            m_touchedRings = player->m_touchedRings;
            m_potentialSlopeMap = player->m_potentialSlopeMap;
            if (player->m_touchingRings) {
                for (unsigned int i = 0; i < player->m_touchingRings->count(); ++i) {
                    m_touchingRings.push_back(player->m_touchingRings->objectAtIndex(i));
                }
            }
#endif
        }

        void apply(PlayerObject* player) const {
            if (!player) return;
            player->m_position = m_position;
            player->setPosition(m_position);
            player->setRotation(m_rotation);
            player->m_positionX = m_positionX;
            player->m_positionY = m_positionY;
            player->m_unmodifiedPositionX = m_unmodifiedPositionX;
            player->m_unmodifiedPositionY = m_unmodifiedPositionY;

            player->m_yVelocity = m_yVelocity;
            player->m_fallSpeed = m_fallSpeed;
            player->m_gravity = m_gravity;
            player->m_gravityMod = m_gravityMod;
            player->m_yVelocityBeforeSlope = m_yVelocityBeforeSlope;
            player->m_yVelocityRelated = m_yVelocityRelated;
            player->m_groundYVelocity = m_groundYVelocity;
            player->m_playerSpeed = m_playerSpeed;
            player->m_vehicleSize = m_vehicleSize;
            player->m_speedMultiplier = m_speedMultiplier;
            player->m_accelerationOrSpeed = m_accelerationOrSpeed;
            player->m_platformerXVelocity = m_platformerXVelocity;

            player->m_isShip = m_isShip;
            player->m_isBird = m_isBird;
            player->m_isBall = m_isBall;
            player->m_isDart = m_isDart;
            player->m_isRobot = m_isRobot;
            player->m_isSpider = m_isSpider;
            player->m_isSwing = m_isSwing;
            player->m_isUpsideDown = m_isUpsideDown;
            player->m_isOnGround = m_isOnGround;
            player->m_isOnGround2 = m_isOnGround2;
            player->m_isOnGround3 = m_isOnGround3;
            player->m_isOnGround4 = m_isOnGround4;
            player->m_isGoingLeft = m_isGoingLeft;
            player->m_isSideways = m_isSideways;
            player->m_isDashing = m_isDashing;
            player->m_dashX = m_dashX;
            player->m_dashY = m_dashY;
            player->m_dashAngle = m_dashAngle;
            player->m_dashStartTime = m_dashStartTime;
            player->m_isOnSlope = m_isOnSlope;
            player->m_wasOnSlope = m_wasOnSlope;
            player->m_slopeAngle = m_slopeAngle;
            player->m_slopeVelocity = m_slopeVelocity;
            player->m_slopeStartTime = m_slopeStartTime;
            player->m_slopeEndTime = m_slopeEndTime;
            player->m_isCollidingWithSlope = m_isCollidingWithSlope;
            player->m_currentSlope = m_currentSlope;
            player->m_currentSlope2 = m_currentSlope2;
            player->m_currentPotentialSlope = m_currentPotentialSlope;
            player->m_currentSlopeYVelocity = m_currentSlopeYVelocity;

            player->m_lastCollisionBottom = m_lastCollisionBottom;
            player->m_lastCollisionTop = m_lastCollisionTop;
            player->m_lastCollisionLeft = m_lastCollisionLeft;
            player->m_lastCollisionRight = m_lastCollisionRight;
            player->m_collidedObject = m_collidedObject;
            player->m_lastGroundObject = m_lastGroundObject;
            player->m_preLastGroundObject = m_preLastGroundObject;
            player->m_stateRingJump = m_stateRingJump;
            player->m_wasJumpBuffered = m_wasJumpBuffered;
            player->m_wasRobotJump = m_wasRobotJump;
            player->m_stateJumpBuffered = m_stateJumpBuffered;
            player->m_stateRingJump2 = m_stateRingJump2;
            player->m_touchedRing = m_touchedRing;
            player->m_touchedCustomRing = m_touchedCustomRing;
            player->m_touchedGravityPortal = m_touchedGravityPortal;
            player->m_touchedPad = m_touchedPad;
            player->m_lastJumpTime = m_lastJumpTime;
            player->m_lastFlipTime = m_lastFlipTime;
            player->m_lastSpiderFlipTime = m_lastSpiderFlipTime;
            player->m_lastLandTime = m_lastLandTime;
            player->m_lastActivatedPortal = m_lastActivatedPortal;
            player->m_lastGroundedPos = m_lastGroundedPos;
            player->m_rotationSpeed = m_rotationSpeed;
            player->m_rotateSpeed = m_rotateSpeed;
            player->m_isRotating = m_isRotating;
            player->m_fixGravityBug = m_fixGravityBug;
            player->m_reverseSync = m_reverseSync;
            player->m_maybeIsFalling = m_maybeIsFalling;
            player->m_stateOnGround = m_stateOnGround;
            player->m_stateNoAutoJump = m_stateNoAutoJump;
            player->m_stateDartSlide = m_stateDartSlide;
            player->m_stateHitHead = m_stateHitHead;
            player->m_stateFlipGravity = m_stateFlipGravity;
            player->m_stateForce = m_stateForce;
            player->m_stateForceVector = m_stateForceVector;
            player->m_affectedByForces = m_affectedByForces;
            player->m_fixRobotJump = m_fixRobotJump;

#ifndef GEODE_IS_ANDROID
            player->m_usedRings = m_usedRings;
            player->m_touchedRings = m_touchedRings;
            player->m_potentialSlopeMap = m_potentialSlopeMap;
            if (player->m_touchingRings) {
                player->m_touchingRings->removeAllObjects();
                for (cocos2d::CCObject* obj : m_touchingRings) {
                    player->m_touchingRings->addObject(obj);
                }
            }
#endif
        }

    private:
        cocos2d::CCPoint m_position{};
        double m_positionX = 0.0;
        double m_positionY = 0.0;
        float m_unmodifiedPositionX = 0.f;
        float m_unmodifiedPositionY = 0.f;
        float m_rotation = 0.f;

        double m_yVelocity = 0.0;
        double m_fallSpeed = 0.0;
        double m_gravity = 0.0;
        float m_gravityMod = 1.f;
        double m_yVelocityBeforeSlope = 0.0;
        double m_yVelocityRelated = 0.0;
        double m_groundYVelocity = 0.0;
        float m_playerSpeed = 1.f;
        float m_vehicleSize = 1.f;
        double m_speedMultiplier = 1.0;
        double m_accelerationOrSpeed = 0.0;
        double m_platformerXVelocity = 0.0;

        bool m_isShip = false;
        bool m_isBird = false;
        bool m_isBall = false;
        bool m_isDart = false;
        bool m_isRobot = false;
        bool m_isSpider = false;
        bool m_isSwing = false;
        bool m_isUpsideDown = false;
        bool m_isOnGround = false;
        bool m_isOnGround2 = false;
        bool m_isOnGround3 = false;
        bool m_isOnGround4 = false;
        bool m_isGoingLeft = false;
        bool m_isSideways = false;
        bool m_isDashing = false;
        double m_dashX = 0.0;
        double m_dashY = 0.0;
        double m_dashAngle = 0.0;
        double m_dashStartTime = 0.0;
        bool m_isOnSlope = false;
        bool m_wasOnSlope = false;
        float m_slopeAngle = 0.f;
        float m_slopeVelocity = 0.f;
        double m_slopeStartTime = 0.0;
        double m_slopeEndTime = 0.0;
        bool m_isCollidingWithSlope = false;
        GameObject* m_currentSlope = nullptr;
        GameObject* m_currentSlope2 = nullptr;
        GameObject* m_currentPotentialSlope = nullptr;
        double m_currentSlopeYVelocity = 0.0;

        int m_lastCollisionBottom = 0;
        int m_lastCollisionTop = 0;
        int m_lastCollisionLeft = 0;
        int m_lastCollisionRight = 0;
        GameObject* m_collidedObject = nullptr;
        GameObject* m_lastGroundObject = nullptr;
        GameObject* m_preLastGroundObject = nullptr;
        bool m_stateRingJump = false;
        bool m_wasJumpBuffered = false;
        bool m_wasRobotJump = false;
        unsigned char m_stateJumpBuffered = 0;
        bool m_stateRingJump2 = false;
        bool m_touchedRing = false;
        bool m_touchedCustomRing = false;
        bool m_touchedGravityPortal = false;
        bool m_touchedPad = false;
        double m_lastJumpTime = 0.0;
        double m_lastFlipTime = 0.0;
        double m_lastSpiderFlipTime = 0.0;
        double m_lastLandTime = 0.0;
        GameObject* m_lastActivatedPortal = nullptr;
        cocos2d::CCPoint m_lastGroundedPos{};
        float m_rotationSpeed = 0.f;
        float m_rotateSpeed = 0.f;
        bool m_isRotating = false;
        bool m_fixGravityBug = false;
        bool m_reverseSync = false;
        bool m_maybeIsFalling = false;
        int m_stateOnGround = 0;
        int m_stateNoAutoJump = 0;
        int m_stateDartSlide = 0;
        int m_stateHitHead = 0;
        int m_stateFlipGravity = 0;
        int m_stateForce = 0;
        cocos2d::CCPoint m_stateForceVector{};
        bool m_affectedByForces = false;
        bool m_fixRobotJump = false;

#ifndef GEODE_IS_ANDROID
        std::unordered_set<int> m_usedRings;
        std::unordered_set<int> m_touchedRings;
        std::unordered_map<int, GameObject*> m_potentialSlopeMap;
        std::vector<cocos2d::CCObject*> m_touchingRings;
#endif
    };

    class BotCheckpointData {
    public:
        BotCheckpointData() = default;

        BotCheckpointData(
            PlayerObject* p1,
            PlayerObject* p2,
            PlayLayer* pl,
            bool holdP1 = false,
            bool holdP2 = false
        )
            : m_p1(p1)
            , m_p2(p2)
            , m_hasP2(p2 != nullptr)
            , m_holdingP1(holdP1)
            , m_holdingP2(holdP2)
            , m_pl(pl) {}

        void apply(PlayerObject* p1, PlayerObject* p2, PlayLayer* pl) const {
            m_pl.apply(pl);
            m_p1.apply(p1);
            if (m_hasP2 && p2) {
                m_p2.apply(p2);
            }
        }

        [[nodiscard]] bool holdingP1() const noexcept { return m_holdingP1; }
        [[nodiscard]] bool holdingP2() const noexcept { return m_holdingP2; }

    private:
        BotPlayerCheckpoint m_p1;
        BotPlayerCheckpoint m_p2;
        bool m_hasP2 = false;
        bool m_holdingP1 = false;
        bool m_holdingP2 = false;
        BotPlayLayerCheckpoint m_pl;
    };

} // namespace gdpp::hooks
