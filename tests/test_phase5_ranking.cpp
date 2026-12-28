#include "TestFramework.hpp"

#include "core/RankingMath.hpp"
#include "core/SessionManager.hpp"

#include <cmath>
#include <limits>

using namespace gdpp::core;

GDPP_TEST(WeightedTotalPPMatchesOsuFormula) {
    // Unsorted input scores: sorted should be [1000, 800, 500, 200]
    std::vector<float> scores = {500.f, 1000.f, 200.f, 800.f};
    float total = computeWeightedTotalPP(scores);

    double expected =
        1000.0 * std::pow(0.95, 0) +
        800.0  * std::pow(0.95, 1) +
        500.0  * std::pow(0.95, 2) +
        200.0  * std::pow(0.95, 3);

    EXPECT_NEAR(total, expected, 1e-2);
    EXPECT_NEAR(computeWeightedContribution(1000.f, 0), 1000.f, 1e-3);
    EXPECT_NEAR(computeWeightedContribution(800.f, 1), 760.f, 1e-3);
    EXPECT_NEAR(computeWeightedContribution(500.f, 2), 451.25f, 1e-2);
}

GDPP_TEST(DeduplicateBestPerLevelKeepsHighestOnly) {
    auto mkScore = [](int32_t levelId, std::string name, float pp) {
        PlayerPPScore s;
        s.levelId = levelId;
        s.levelName = std::move(name);
        s.earnedPP = pp;
        return s;
    };

    std::vector<PlayerPPScore> raw = {
        mkScore(10, "A", 200.f),
        mkScore(10, "A", 350.f),
        mkScore(10, "A", 180.f),
        mkScore(20, "B", 500.f),
        mkScore(30, "C", 100.f)
    };

    auto best = deduplicateBestPerLevel(raw);
    EXPECT_EQ(best.size(), 3u);
    EXPECT_EQ(best[0].levelId, 20);
    EXPECT_NEAR(best[0].earnedPP, 500.f, 1e-3);
    EXPECT_NEAR(best[0].weightedPP, 500.f, 1e-3);

    EXPECT_EQ(best[1].levelId, 10);
    EXPECT_NEAR(best[1].earnedPP, 350.f, 1e-3);
    EXPECT_NEAR(best[1].weightedPP, 350.f * 0.95f, 1e-2);

    EXPECT_EQ(best[2].levelId, 30);
    EXPECT_NEAR(best[2].earnedPP, 100.f, 1e-3);
    EXPECT_NEAR(best[2].weightedPP, 100.f * 0.95f * 0.95f, 1e-2);
}

GDPP_TEST(GlobalLeaderboardSortingAndCompetitionRanks) {
    auto mkPlayer = [](int32_t id, std::string name, float total, float best) {
        PlayerProfile p;
        p.accountId = id;
        p.username = std::move(name);
        p.totalPP = total;
        p.bestPlayPP = best;
        return p;
    };

    std::vector<PlayerProfile> players = {
        mkPlayer(5, "TieB", 800.f, 400.f),
        mkPlayer(2, "Top", 1200.f, 600.f),
        mkPlayer(3, "TieA", 800.f, 400.f),
        mkPlayer(9, "Fourth", 500.f, 300.f)
    };

    sortAndRankGlobalLeaderboard(players);
    EXPECT_EQ(players[0].accountId, 2);
    EXPECT_EQ(players[0].globalRank, 1);

    // SQL RANK() tie-breaking: account 3 before account 5, both rank #2, next is rank #4
    EXPECT_EQ(players[1].accountId, 3);
    EXPECT_EQ(players[1].globalRank, 2);
    EXPECT_EQ(players[2].accountId, 5);
    EXPECT_EQ(players[2].globalRank, 2);

    EXPECT_EQ(players[3].accountId, 9);
    EXPECT_EQ(players[3].globalRank, 4);
}

GDPP_TEST(ScorePayloadBoundaryValidation) {
    ScoreSubmissionPayload valid{
        .levelId = 123,
        .levelVersion = 1,
        .levelName = "Test",
        .earnedPP = 240.f,
        .maxPP = 300.f,
        .cleanChokes = 2,
        .totalChokes = 3,
        .noclipMisses = 1.25f,
        .progressPct = 100.f,
        .isRankedEligible = true
    };
    EXPECT_TRUE(validateScorePayload(valid).valid);

    auto unranked = valid;
    unranked.isRankedEligible = false;
    EXPECT_FALSE(validateScorePayload(unranked).valid);

    auto overMax = valid;
    overMax.earnedPP = 301.f;
    EXPECT_FALSE(validateScorePayload(overMax).valid);

    auto badChokes = valid;
    badChokes.cleanChokes = 4;
    badChokes.totalChokes = 3;
    EXPECT_FALSE(validateScorePayload(badChokes).valid);

    auto badPct = valid;
    badPct.progressPct = 101.f;
    EXPECT_FALSE(validateScorePayload(badPct).valid);

    auto negMiss = valid;
    negMiss.noclipMisses = -1.f;
    EXPECT_FALSE(validateScorePayload(negMiss).valid);

    auto badLevel = valid;
    badLevel.levelId = 0;
    EXPECT_FALSE(validateScorePayload(badLevel).valid);

    auto unrated = valid;
    unrated.isRated = false;
    unrated.starsCount = 0;
    EXPECT_FALSE(validateScorePayload(unrated).valid);

    auto overCeiling = valid;
    overCeiling.maxPP = 1500.f;
    overCeiling.earnedPP = 1400.f;
    EXPECT_FALSE(validateScorePayload(overCeiling).valid);
}

GDPP_TEST(UnratedLevelAwardsZeroRankedPP) {
    SessionManager mgr;
    LevelDifficultyProfile profile;
    profile.levelId = 888;
    profile.levelVersion = 1;
    profile.starsCount = 0;
    profile.starRating = 7.0f;
    profile.maxPP = 350.f;
    profile.curve.push_back(StrainBucket{
        .progressPct = 50.f,
        .startX = 0.f,
        .endX = 500.f,
        .strain = 5.f,
        .ppWeight = 350.f
    });

    mgr.armForLevel(888, 1, "Unrated Test", 0);
    mgr.beginSession(888, 1, profile);
    EXPECT_FALSE(mgr.state().isRated);
    EXPECT_FALSE(mgr.state().integrity.isRanked);

    mgr.onPhysicsTick(600.f, 100.f, 200u);
    auto done = mgr.completeRun();
    EXPECT_FALSE(done.isRated);
    EXPECT_FALSE(done.integrity.isRanked);
    EXPECT_NEAR(done.rankedPP(), 0.f, 1e-5);
}

GDPP_TEST(AutoplayEnforcesSafeModeAndZeroRankedPP) {
    SessionManager mgr;
    std::vector<TickInput> replay = {
        TickInput{.tick = 10, .isPress = true, .isPlayer2 = false},
        TickInput{.tick = 20, .isPress = false, .isPlayer2 = false},
        TickInput{.tick = 50, .isPress = true, .isPlayer2 = false},
        TickInput{.tick = 60, .isPress = false, .isPlayer2 = false}
    };

    mgr.armForAutoplay(58225929, 1, "Leyak", replay);
    EXPECT_TRUE(mgr.isArmedForLevel(58225929));

    mgr.beginSession(58225929, 1);
    EXPECT_TRUE(mgr.isActive());
    EXPECT_TRUE(mgr.isAutoplay());
    EXPECT_TRUE(mgr.isSafeModeEnforced());
    EXPECT_FALSE(mgr.state().isRated);
    EXPECT_FALSE(mgr.state().integrity.isRanked);
    EXPECT_NEAR(mgr.state().maxPossiblePP, 0.f, 1e-5);

    // 480 half-ticks/s -> tick 10 is half-tick 20
    auto d1 = mgr.pollAutoplayInputs(18);
    EXPECT_EQ(d1.size(), 0u);
    auto d2 = mgr.pollAutoplayInputs(20);
    EXPECT_EQ(d2.size(), 1u);
    EXPECT_TRUE(d2[0].isPress);
    EXPECT_TRUE(mgr.state().autoplayHolding);

    auto d3 = mgr.pollAutoplayInputs(40);
    EXPECT_EQ(d3.size(), 1u);
    EXPECT_FALSE(d3[0].isPress);
    EXPECT_FALSE(mgr.state().autoplayHolding);

    auto done = mgr.completeRun();
    EXPECT_NEAR(done.rankedPP(), 0.f, 1e-5);
    EXPECT_TRUE(mgr.isSafeModeEnforced());
}

GDPP_TEST(RecordBotCheckpointRollbackAndPlaybackSeek) {
    SessionManager mgr;
    mgr.armForRecordBot(58225929, 1, "Leyak", 10);
    EXPECT_TRUE(mgr.isArmedForLevel(58225929));

    mgr.beginSession(58225929, 1);
    EXPECT_TRUE(mgr.isRecordingBot());
    EXPECT_TRUE(mgr.isSafeModeEnforced());
    EXPECT_FALSE(mgr.state().isRated);
    EXPECT_FALSE(mgr.state().integrity.isRanked);

    // Record P1 press at 10, release at 30, press at 50 (still held at checkpoint 60), plus post-checkpoint click at 80
    mgr.recordBotInput(10, true, false);
    mgr.recordBotInput(30, false, false);
    mgr.recordBotInput(50, true, false);
    mgr.recordBotInput(80, false, false);
    EXPECT_EQ(mgr.state().recordedInputCount, 4u);

    // Rollback to checkpoint at frame 60: drops tick 80, inserts release for held P1 at frame 60
    mgr.rollbackRecordedInputsAfter(60);
    auto saved = mgr.recordedInputs();
    EXPECT_EQ(saved.size(), 4u);
    EXPECT_EQ(saved[0].tick, 10u);
    EXPECT_TRUE(saved[0].isPress);
    EXPECT_EQ(saved[1].tick, 30u);
    EXPECT_FALSE(saved[1].isPress);
    EXPECT_EQ(saved[2].tick, 50u);
    EXPECT_TRUE(saved[2].isPress);
    EXPECT_EQ(saved[3].tick, 60u);
    EXPECT_FALSE(saved[3].isPress);

    auto done = mgr.completeRun();
    EXPECT_NEAR(done.rankedPP(), 0.f, 1e-5);

    // Switch to Autoplay with the recorded inputs and verify seek + hold restoration
    mgr.armForAutoplay(58225929, 1, "Leyak", saved);
    mgr.beginSession(58225929, 1);
    EXPECT_TRUE(mgr.isAutoplay());
    EXPECT_TRUE(mgr.isAutoplayButtonDownAt(55, false));
    EXPECT_FALSE(mgr.isAutoplayButtonDownAt(60, false));
    EXPECT_EQ(mgr.autoplayMaxFrame(), 60u);

    mgr.seekAutoplay(45);
    auto next = mgr.pollAutoplayInputs(100);
    EXPECT_EQ(next.size(), 1u);
    EXPECT_EQ(next[0].tick, 50u);
    EXPECT_TRUE(next[0].isPress);
    auto rel = mgr.pollAutoplayInputs(120);
    EXPECT_EQ(rel.size(), 1u);
    EXPECT_EQ(rel[0].tick, 60u);
    EXPECT_FALSE(rel[0].isPress);
}

GDPP_TEST(RankingMathEdgeCasesNoNaN) {
    EXPECT_NEAR(computeWeightedTotalPP({}), 0.f, 1e-5);

    std::vector<float> dirty = {
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -50.f,
        100.f
    };
    float total = computeWeightedTotalPP(dirty);
    EXPECT_TRUE(std::isfinite(total));
    EXPECT_NEAR(total, 100.f, 1e-3);
}
