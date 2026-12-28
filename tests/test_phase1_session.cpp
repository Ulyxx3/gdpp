#include "TestFramework.hpp"

#include "core/SessionManager.hpp"
#include "core/Types.hpp"

using namespace gdpp::core;

GDPP_TEST(ArmAndLevelMatching) {
    SessionManager mgr;
    EXPECT_FALSE(mgr.isArmedForLevel(12345));
    EXPECT_FALSE(mgr.isActive());
    EXPECT_FALSE(mgr.isSafeModeEnforced());

    mgr.armForLevel(12345, 3, "Bloodbath");
    EXPECT_TRUE(mgr.isArmedForLevel(12345));
    EXPECT_FALSE(mgr.isArmedForLevel(99999));
    EXPECT_EQ(mgr.levelName(), std::string("Bloodbath"));

    mgr.disarm();
    EXPECT_FALSE(mgr.isArmedForLevel(12345));
}

GDPP_TEST(SafeModeInvariantMatchesActiveSession) {
    SessionManager mgr;
    mgr.beginSession(42, 1);
    EXPECT_TRUE(mgr.isActive());
    EXPECT_TRUE(mgr.isSafeModeEnforced());
    EXPECT_EQ(mgr.state().levelId, 42);
    EXPECT_EQ(mgr.state().levelVersion, 1);

    mgr.resetAttempt();
    EXPECT_TRUE(mgr.isActive());
    EXPECT_TRUE(mgr.isSafeModeEnforced());

    auto completed = mgr.completeRun();
    EXPECT_TRUE(completed.completed);
    EXPECT_TRUE(mgr.isSafeModeEnforced());

    mgr.endSession();
    EXPECT_FALSE(mgr.isActive());
    EXPECT_FALSE(mgr.isSafeModeEnforced());
}

GDPP_TEST(HalfTickConversionMatchesGD2208) {
    EXPECT_EQ(halfTicksToTicks(0), 0u);
    EXPECT_EQ(halfTicksToTicks(1), 0u);
    EXPECT_EQ(halfTicksToTicks(2), 1u);
    EXPECT_EQ(halfTicksToTicks(480), 240u);
    EXPECT_EQ(halfTicksToTicks(961), 480u);
}

GDPP_TEST(RisingEdgeCollisionDeduplication) {
    SessionManager mgr;
    mgr.beginSession(100, 2);

    // Three consecutive colliding ticks count as 1 miss and 3 dead ticks
    mgr.onNoclipCollision(120.f, 200, 8);
    mgr.onPhysicsTick(120.f, 10.f, 200);
    mgr.onNoclipCollision(122.f, 202, 8);
    mgr.onPhysicsTick(122.f, 10.2f, 202);
    mgr.onNoclipCollision(124.f, 204, 8);
    mgr.onPhysicsTick(124.f, 10.4f, 204);

    EXPECT_EQ(mgr.state().deadTicks, 3u);
    EXPECT_EQ(mgr.state().totalNoclipMisses, 1u);
    EXPECT_EQ(mgr.state().totalTicks, 3u);
    EXPECT_EQ(mgr.state().currentTick, 102u);
    EXPECT_TRUE(mgr.lastCollision().has_value());
    EXPECT_EQ(mgr.lastCollision()->objectId, 8);
    EXPECT_EQ(mgr.lastCollision()->tick, 102u);

    // Clear tick resets the rising-edge latch
    mgr.onPhysicsTick(130.f, 11.f, 206);
    EXPECT_EQ(mgr.state().deadTicks, 3u);
    EXPECT_EQ(mgr.state().totalNoclipMisses, 1u);

    // Next hit counts as miss #2
    mgr.onNoclipCollision(160.f, 208, 39);
    mgr.onPhysicsTick(160.f, 12.f, 208);
    EXPECT_EQ(mgr.state().deadTicks, 4u);
    EXPECT_EQ(mgr.state().totalNoclipMisses, 2u);
}

GDPP_TEST(ResetAttemptClearsStatsAndAppliesIntegrity) {
    SessionManager mgr;
    mgr.beginSession(77, 1);

    mgr.onNoclipCollision(50.f, 100, 8);
    mgr.onPhysicsTick(50.f, 25.f, 100);
    EXPECT_EQ(mgr.state().totalNoclipMisses, 1u);
    EXPECT_EQ(mgr.state().deadTicks, 1u);
    EXPECT_TRUE(mgr.state().integrity.isRanked);

    RunIntegrityStatus unranked;
    unranked.addViolation("Eclipse Speedhack active (0.500x)");
    unranked.addViolation("Practice mode active");

    mgr.resetAttempt(unranked);
    EXPECT_TRUE(mgr.isActive());
    EXPECT_TRUE(mgr.isSafeModeEnforced());
    EXPECT_EQ(mgr.state().totalNoclipMisses, 0u);
    EXPECT_EQ(mgr.state().deadTicks, 0u);
    EXPECT_EQ(mgr.state().totalTicks, 0u);
    EXPECT_NEAR(mgr.state().progressPct, 0.f, 1e-4);
    EXPECT_FALSE(mgr.lastCollision().has_value());
    EXPECT_FALSE(mgr.state().integrity.isRanked);
    EXPECT_EQ(mgr.state().integrity.violations.size(), 2u);

    // Clean reset restores ranked status
    mgr.resetAttempt(RunIntegrityStatus{});
    EXPECT_TRUE(mgr.state().integrity.isRanked);
    EXPECT_EQ(mgr.state().integrity.violations.size(), 0u);

    // Runtime violation flips back to unranked
    mgr.markUnranked("Eclipse Bot active");
    EXPECT_FALSE(mgr.state().integrity.isRanked);
    EXPECT_EQ(mgr.state().integrity.violations.size(), 1u);
}

GDPP_TEST(CompleteRunAndEndSession) {
    SessionManager mgr;
    LevelDifficultyProfile profile;
    profile.levelId = 555;
    profile.levelVersion = 4;
    profile.starRating = 8.5f;
    profile.maxPP = 620.f;
    profile.chokePoints.push_back(ChokePoint{
        .id = 1,
        .startX = 300.f,
        .endX = 450.f,
        .peakX = 380.f,
        .progressPct = 42.f,
        .peakStrain = 14.2f,
        .minWindowTicks = 2,
        .ppWeight = 180.f
    });

    mgr.beginSession(555, 4, profile);
    EXPECT_NEAR(mgr.state().maxPossiblePP, 620.f, 1e-4);
    EXPECT_EQ(mgr.state().sections.size(), 1u);
    EXPECT_TRUE(mgr.state().sections[0].isChokePoint);
    EXPECT_EQ(mgr.state().sections[0].status, SectionStatus::Pending);

    // Post-completion ticks/collisions are ignored
    auto snap = mgr.completeRun();
    EXPECT_TRUE(snap.completed);
    EXPECT_NEAR(snap.progressPct, 100.f, 1e-4);

    mgr.onNoclipCollision(900.f, 500, 8);
    mgr.onPhysicsTick(900.f, 100.f, 500);
    EXPECT_EQ(mgr.state().totalNoclipMisses, 0u);

    mgr.endSession();
    EXPECT_FALSE(mgr.isActive());
    EXPECT_FALSE(mgr.activeProfile().has_value());
    EXPECT_EQ(mgr.state().sections.size(), 0u);
}

