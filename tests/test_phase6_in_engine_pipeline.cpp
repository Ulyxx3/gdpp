#include "TestFramework.hpp"

#include "core/AnticipationPlanner.hpp"
#include "core/LevelData.hpp"
#include "core/PathProvider.hpp"
#include "core/PathfinderTree.hpp"
#include "core/PhysicsSim.hpp"
#include "core/RouteHumanizer.hpp"
#include "core/SessionManager.hpp"
#include "core/TrajectoryPreview.hpp"

#include <cmath>
#include <vector>

using namespace gdpp::core;

namespace {
    LevelData makeSingleSpikeLevel() {
        LevelData lvl;
        lvl.header.startMode = PlayerMode::Cube;
        lvl.header.startSpeedMult = 1.0f;
        // Single standard spike at x = 300
        lvl.addObject(LevelObject{.id = 8, .x = 300.f, .y = 15.f}, true);
        lvl.levelEndX = 520.f;
        lvl.finalize();
        return lvl;
    }
} // namespace

GDPP_TEST(HumanRouteScorePrefersCleanCenteredLowClickPath) {
    float cleanScore = computeHumanRouteScore(
        /*progressX=*/1200.f,
        /*minClearance=*/28.f,
        /*totalClicks=*/4u,
        /*microTapCount=*/0u,
        /*localCps=*/3.5f
    );
    float spamScore = computeHumanRouteScore(
        /*progressX=*/1200.f,
        /*minClearance=*/4.f,
        /*totalClicks=*/18u,
        /*microTapCount=*/5u,
        /*localCps=*/15.f
    );
    EXPECT_TRUE(cleanScore > spamScore + 500.f);
}

GDPP_TEST(PruneRedundantInputsRemovesJunkAndChatter) {
    // Synthetic verifier: player must hold around [100, 120]; any other clicks are pure junk.
    SurvivalCheckFn survives = [](std::vector<TickInput> const& candidate, uint32_t /*fromTick*/) {
        bool holdingAt110 = false;
        for (auto const& inp : candidate) {
            if (inp.tick > 110u) break;
            holdingAt110 = inp.isPress;
        }
        return holdingAt110;
    };

    std::vector<TickInput> noisy = {
        {.tick = 10, .isPress = true, .isPlayer2 = false},
        {.tick = 18, .isPress = false, .isPlayer2 = false},
        {.tick = 100, .isPress = true, .isPlayer2 = false},
        {.tick = 108, .isPress = false, .isPlayer2 = false}, // 3-tick micro-chatter gap
        {.tick = 111, .isPress = true, .isPlayer2 = false},
        {.tick = 128, .isPress = false, .isPlayer2 = false},
        {.tick = 200, .isPress = true, .isPlayer2 = false},
        {.tick = 212, .isPress = false, .isPlayer2 = false},
    };

    auto pruned = pruneRedundantInputs(noisy, survives);
    EXPECT_TRUE(survives(pruned, 0u));
    // Junk clicks at 10-18, 200-212 and chatter 108-111 should all vanish -> only [100, 128] remains
    EXPECT_EQ(pruned.size(), 2u);
    EXPECT_EQ(pruned[0].tick, 100u);
    EXPECT_TRUE(pruned[0].isPress);
    EXPECT_EQ(pruned[1].tick, 128u);
    EXPECT_FALSE(pruned[1].isPress);
}

GDPP_TEST(CenterInputWindowsShiftsOffCenterClickToSafeCenter) {
    // Safe window for the press at index 0 is [90, 110] (21 ticks wide); release is fixed at 140.
    // Start intentionally off-center at tick 92 (early=2, late=18) -> should shift toward ~100!
    SurvivalCheckFn survives = [](std::vector<TickInput> const& candidate, uint32_t /*fromTick*/) {
        if (candidate.empty()) return false;
        const uint32_t pressTick = candidate[0].tick;
        return pressTick >= 90u && pressTick <= 110u;
    };

    std::vector<TickInput> inputs = {
        {.tick = 92, .isPress = true, .isPlayer2 = false},
        {.tick = 140, .isPress = false, .isPlayer2 = false}
    };
    auto res = centerInputWindows(inputs, {}, survives, 32);
    EXPECT_EQ(res.inputs.size(), 2u);
    EXPECT_EQ(res.actions.size(), 2u);
    // Centered press tick should be ~100 (within 1 tick due to integer rounding)
    EXPECT_TRUE(res.inputs[0].tick >= 99u && res.inputs[0].tick <= 101u);
    EXPECT_TRUE(res.actions[0].windowTicks >= 19u && res.actions[0].windowTicks <= 23u);
    EXPECT_NEAR(res.actions[0].windowMs, res.actions[0].windowTicks * (1000.0 / PHYSICS_TPS), 0.1);
}

GDPP_TEST(TrajectoryPreviewDetectsCleanJumpAndCrashWhenDeleted) {
    auto lvl = makeSingleSpikeLevel();
    // At 1x speed (311.58 u/s), x=300 is reached around tick 231. Jumping at tick 185 clears cleanly.
    std::vector<TickInput> cleanInputs = {
        {.tick = 185, .isPress = true, .isPlayer2 = false},
        {.tick = 205, .isPress = false, .isPlayer2 = false}
    };

    auto snap = buildVisualSnapshotFromLevelData(lvl, cleanInputs, 1001, 1, 500u);
    EXPECT_TRUE(!snap.hitboxes.empty());
    EXPECT_TRUE(!snap.trajectory.empty());

    auto cleanPreview = simulatePreviewFromEdit(lvl, &snap, cleanInputs, 0u, 500u);
    EXPECT_FALSE(cleanPreview.died);
    EXPECT_TRUE(!cleanPreview.samples.empty());
    EXPECT_TRUE(cleanPreview.samples.back().x >= lvl.levelEndX - 5.f);

    // Removing the jump should cause death on the spike near x = 300!
    std::vector<TickInput> emptyInputs;
    auto crashPreview = simulatePreviewFromEdit(lvl, &snap, emptyInputs, 100u, 500u);
    EXPECT_TRUE(crashPreview.died);
    EXPECT_TRUE(crashPreview.deathX > 250.f && crashPreview.deathX < 340.f);
    EXPECT_TRUE(crashPreview.deathTick > 100u);
}

GDPP_TEST(SessionManagerInEngineScanAndSnapshotLifecycle) {
    SessionManager mgr;
    InEngineScanRequest req;
    req.levelId = 4242;
    req.levelVersion = 2;
    req.levelName = "TestScan";
    req.starsCount = 10;
    req.analyzeOnly = false;
    req.startFromTick = 120;
    req.seedInputs = {{.tick = 40, .isPress = true}, {.tick = 60, .isPress = false}};
    req.openEditorOnFinish = true;

    mgr.armForInEngineScan(req);
    EXPECT_TRUE(mgr.isArmedForLevel(4242));
    mgr.beginSession(4242, 2);
    EXPECT_TRUE(mgr.isActive());
    EXPECT_TRUE(mgr.isInEngineScanning());
    EXPECT_TRUE(mgr.isSafeModeEnforced());
    EXPECT_FALSE(mgr.state().isRated);
    EXPECT_FALSE(mgr.state().integrity.isRanked);
    EXPECT_EQ(mgr.inEngineRequest().startFromTick, 120u);
    EXPECT_EQ(mgr.inEngineRequest().seedInputs.size(), 2u);
    EXPECT_TRUE(mgr.inEngineRequest().openEditorOnFinish);

    LevelVisualSnapshot snap;
    snap.levelId = 4242;
    snap.levelVersion = 2;
    snap.levelEndX = 1000.f;
    snap.trajectory.push_back(TrajectorySample{.tick = 10, .x = 12.f, .y = 15.f});
    mgr.cacheVisualSnapshot(snap);
    auto fetched = mgr.getCachedVisualSnapshot(4242, 2);
    EXPECT_TRUE(fetched.has_value());
    EXPECT_EQ(fetched->trajectory.size(), 1u);

    mgr.setPendingPostScanAction(4242, true);
    auto wrong = mgr.consumePendingPostScanAction(9999);
    EXPECT_FALSE(wrong.has_value());
    auto right = mgr.consumePendingPostScanAction(4242);
    EXPECT_TRUE(right.has_value());
    EXPECT_TRUE(right->openEditor);
    EXPECT_FALSE(mgr.consumePendingPostScanAction(4242).has_value());

    // Autoplay startFromTick persistence
    mgr.armForAutoplay(4242, 2, "TestScan", req.seedInputs, 240u);
    mgr.beginSession(4242, 2);
    EXPECT_TRUE(mgr.isAutoplay());
    EXPECT_EQ(mgr.autoplayStartTick(), 240u);
    mgr.endSession();
    EXPECT_EQ(mgr.autoplayStartTick(), 0u);
}

GDPP_TEST(SchemaVersionBumpedTo4) {
    LevelDifficultyProfile p;
    EXPECT_EQ(p.schemaVersion, 4u);
    EXPECT_EQ(PROFILE_SCHEMA_VERSION, 4u);
}

GDPP_TEST(LookaheadPrefersCoastWhenCoastSurvivesSafely) {
    std::vector<LookaheadCandidateMetrics> options = {
        {
            .kind = LookaheadActionKind::Coast,
            .survivedTicks = 160,
            .horizonTicks = 160,
            .startX = 100.f,
            .maxX = 310.f,
            .minRedClearance = 30.f,
            .changesHoldState = false,
            .survivedFullHorizon = true
        },
        {
            .kind = LookaheadActionKind::TapNow,
            .survivedTicks = 160,
            .horizonTicks = 160,
            .startX = 100.f,
            .maxX = 310.f,
            .minRedClearance = 30.f,
            .changesHoldState = true,
            .holdDurationTicks = 10,
            .survivedFullHorizon = true
        }
    };
    auto d = selectBestLookaheadOption(options, 28);
    EXPECT_EQ(d.bestIndex, 0u);
    EXPECT_FALSE(d.allOptionsDieSoon);
}

GDPP_TEST(LookaheadChoosesClickOrHoldToAvoidUpcomingDeath) {
    std::vector<LookaheadCandidateMetrics> options = {
        {
            .kind = LookaheadActionKind::Coast,
            .survivedTicks = 32,
            .horizonTicks = 160,
            .startX = 200.f,
            .maxX = 242.f,
            .minRedClearance = 0.f,
            .changesHoldState = false,
            .survivedFullHorizon = false
        },
        {
            .kind = LookaheadActionKind::TapNow,
            .survivedTicks = 160,
            .horizonTicks = 160,
            .startX = 200.f,
            .maxX = 410.f,
            .minRedClearance = 22.f,
            .changesHoldState = true,
            .holdDurationTicks = 10,
            .survivedFullHorizon = true
        }
    };
    auto d = selectBestLookaheadOption(options, 28);
    EXPECT_EQ(d.bestIndex, 1u);
    EXPECT_FALSE(d.allOptionsDieSoon);
}

GDPP_TEST(LookaheadPrefersHigherRedClearanceAndAvoidsMicroTap) {
    std::vector<LookaheadCandidateMetrics> options = {
        {
            .kind = LookaheadActionKind::TapNow,
            .survivedTicks = 160,
            .horizonTicks = 160,
            .startX = 300.f,
            .maxX = 500.f,
            .minRedClearance = 4.f,
            .changesHoldState = true,
            .holdDurationTicks = 4, // micro-tap < 8 ticks
            .survivedFullHorizon = true
        },
        {
            .kind = LookaheadActionKind::DelayedClick,
            .survivedTicks = 160,
            .horizonTicks = 160,
            .startX = 300.f,
            .maxX = 500.f,
            .minRedClearance = 28.f,
            .changesHoldState = true,
            .holdDurationTicks = 12,
            .survivedFullHorizon = true
        }
    };
    auto d = selectBestLookaheadOption(options, 28);
    EXPECT_EQ(d.bestIndex, 1u);
    EXPECT_FALSE(d.allOptionsDieSoon);
}

GDPP_TEST(LookaheadTriggersBacktrackWhenAllOptionsDieSoon) {
    std::vector<LookaheadCandidateMetrics> options = {
        {
            .kind = LookaheadActionKind::Coast,
            .survivedTicks = 12,
            .horizonTicks = 160,
            .startX = 500.f,
            .maxX = 515.f,
            .survivedFullHorizon = false
        },
        {
            .kind = LookaheadActionKind::Hold,
            .survivedTicks = 18,
            .horizonTicks = 160,
            .startX = 500.f,
            .maxX = 524.f,
            .changesHoldState = true,
            .holdDurationTicks = 18,
            .survivedFullHorizon = false
        },
        {
            .kind = LookaheadActionKind::TapNow,
            .survivedTicks = 16,
            .horizonTicks = 160,
            .startX = 500.f,
            .maxX = 521.f,
            .changesHoldState = true,
            .holdDurationTicks = 10,
            .survivedFullHorizon = false
        }
    };
    auto d = selectBestLookaheadOption(options, 28);
    EXPECT_TRUE(d.allOptionsDieSoon);
    EXPECT_EQ(d.bestIndex, 1u);
}

GDPP_TEST(AnticipationCorridorAlignsBeforePinchPoint) {
    // Open corridor initially, then a tight upper opening [210, 270] at x = 500..560
    std::vector<CorridorObstacle> obs = {
        {.minX = 500.f, .minY = 0.f,   .maxX = 560.f, .maxY = 200.f, .isHazard = true},
        {.minX = 500.f, .minY = 280.f, .maxX = 560.f, .maxY = 360.f, .isHazard = true},
    };
    CorridorPlanner planner;
    planner.compute(/*playerX=*/0.f, /*playerY=*/100.f, /*speed=*/311.58f, obs, 15.f, 360.f);
    EXPECT_TRUE(!planner.slices().empty());

    // TargetY at the pinch (x = 530) should be right inside [210, 270] (~240)
    float atPinch = planner.sampleTargetY(530.f);
    EXPECT_TRUE(atPinch >= 210.f && atPinch <= 270.f);
    // And earlier slice (x = 390) should already be ramping UP toward the upper pinch point!
    float beforePinch = planner.sampleTargetY(390.f);
    float farBefore = planner.sampleTargetY(90.f);
    EXPECT_TRUE(beforePinch > farBefore + 15.f);
    EXPECT_TRUE(beforePinch < atPinch);
}

GDPP_TEST(AnticipationTrapAvoidsGreedyCorner) {
    // Option 0: greedy jump clears obstacle 1, survives full horizon, BUT ends boxed in (escapeProbeSurvived=false).
    // Option 1: aligned path clears obstacle 1, stays on targetY, and retains full escape margin ahead.
    std::vector<AnticipatoryRolloutMetrics> options = {
        {
            .survivedTicks = 300,
            .horizonTicks = 300,
            .survivedFullHorizon = true,
            .startX = 100.f,
            .maxX = 480.f,
            .endX = 480.f,
            .endY = 280.f,
            .endVy = 6.0f,
            .targetYAtEnd = 140.f,
            .nextTargetY = 120.f,
            .gapHeightAtEnd = 80.f,
            .minRedClearance = 18.f,
            .escapeProbeSurvived = false,
            .escapeProbeClearance = 0.f,
            .isCoast = true
        },
        {
            .survivedTicks = 300,
            .horizonTicks = 300,
            .survivedFullHorizon = true,
            .startX = 100.f,
            .maxX = 480.f,
            .endX = 480.f,
            .endY = 142.f,
            .endVy = -0.5f,
            .targetYAtEnd = 140.f,
            .nextTargetY = 120.f,
            .gapHeightAtEnd = 80.f,
            .minRedClearance = 22.f,
            .escapeProbeSurvived = true,
            .escapeProbeClearance = 28.f,
            .isCoast = false,
            .clickCount = 1,
            .minHoldTicks = 14
        }
    };
    auto d = selectBestAnticipatoryOption(options, 32);
    EXPECT_EQ(d.bestIndex, 1u);
    EXPECT_FALSE(d.allOptionsDieSoon);
}

GDPP_TEST(BacktrackControllerExhaustsAllStrategiesBeforePoppingAndCapsPerFrame) {
    BacktrackController bt;
    EXPECT_TRUE(bt.shouldSaveCheckpoint(200, false));
    uint32_t c1 = bt.pushCheckpoint(200, 10.f);

    // Too close without major transition -> rejected (stops 30-tick spam checkpoints)
    EXPECT_FALSE(bt.shouldSaveCheckpoint(250, false));
    // Meaningful spacing -> accepted
    EXPECT_TRUE(bt.shouldSaveCheckpoint(400, false));
    uint32_t c2 = bt.pushCheckpoint(400, 20.f);
    EXPECT_EQ(bt.stackSize(), 2u);

    // 1. Frame rate-limit: two calls on renderFrameIndex=1 -> 2nd is RateLimitedThisFrame!
    auto d1 = bt.requestBacktrack(/*renderFrameIndex=*/1, /*ticksSurvived=*/50);
    EXPECT_EQ(d1.kind, BacktrackResultKind::TryStrategyOnCheckpoint);
    EXPECT_EQ(d1.checkpointId, c2);
    EXPECT_EQ(d1.branchNumber, 1u);

    auto blocked = bt.requestBacktrack(/*renderFrameIndex=*/1, /*ticksSurvived=*/50);
    EXPECT_EQ(blocked.kind, BacktrackResultKind::RateLimitedThisFrame);

    // 2. Two rapid deaths (<15t) escalate c2 to exact 0% fast-forward fallback!
    auto d2 = bt.requestBacktrack(2, 5);
    EXPECT_EQ(d2.checkpointId, c2);
    EXPECT_EQ(d2.branchNumber, 2u);
    EXPECT_FALSE(d2.useFastForwardFromStart);

    auto d3 = bt.requestBacktrack(3, 4);
    EXPECT_EQ(d3.checkpointId, c2);
    EXPECT_EQ(d3.branchNumber, 3u);
    EXPECT_TRUE(d3.useFastForwardFromStart);

    // 3. Exhaust remaining strategies 4..7 on c2 BEFORE stepping back to c1!
    for (uint8_t expected = 4; expected <= 7; ++expected) {
        auto dn = bt.requestBacktrack(expected, 40);
        EXPECT_EQ(dn.kind, BacktrackResultKind::TryStrategyOnCheckpoint);
        EXPECT_EQ(dn.checkpointId, c2);
        EXPECT_EQ(dn.branchNumber, expected);
    }

    // Now c2 is fully exhausted -> steps back to c1!
    auto backToC1 = bt.requestBacktrack(10, 40);
    EXPECT_EQ(backToC1.kind, BacktrackResultKind::TryStrategyOnCheckpoint);
    EXPECT_EQ(backToC1.checkpointId, c1);
    EXPECT_EQ(backToC1.branchNumber, 1u);
}

GDPP_TEST(IntermediateTimingBeatsEarliestAndLatestEdges) {
    // 1. Multi-point sampling covers 0%, 25%, 50%, 75%, 100%
    auto samples = sampleInteriorTimings(100u, 140u);
    EXPECT_EQ(samples.size(), 5u);
    EXPECT_EQ(samples[0], 100u);
    EXPECT_EQ(samples[1], 110u);
    EXPECT_EQ(samples[2], 120u);
    EXPECT_EQ(samples[3], 130u);
    EXPECT_EQ(samples[4], 140u);

    // 2. Wide surviving cluster: interior center (120) strictly beats edges (100 and 140)
    std::vector<AnticipatoryRolloutMetrics> cluster;
    for (uint32_t off : samples) {
        cluster.push_back(AnticipatoryRolloutMetrics{
            .survivedTicks = 288,
            .horizonTicks = 288,
            .survivedFullHorizon = true,
            .startX = 0.f,
            .maxX = 370.f,
            .endX = 370.f,
            .endY = 15.f,
            .endVy = 0.f,
            .targetYAtEnd = 15.f,
            .nextTargetY = 15.f,
            .gapHeightAtEnd = 200.f,
            .minRedClearance = 20.f,
            .escapeProbeSurvived = true,
            .escapeProbeClearance = 25.f,
            .isCoast = false,
            .pressCount = 1,
            .isDiscreteMode = true,
            .isTimedAction = true,
            .timingOffsetTicks = off,
            .minHoldTicks = 11
        });
    }
    auto dCluster = selectBestAnticipatoryOption(cluster, 30u);
    EXPECT_EQ(dCluster.bestIndex, 2u); // 120 (50% center)

    // 3. Real PhysicsSim course: spike 1 at x=300, overhead spike at x=210 (earliest hits) &
    //    late jump clips spike 1 — interior timing clears cleanly!
    LevelData lvl;
    lvl.header.startMode = PlayerMode::Cube;
    lvl.header.startSpeedMult = 1.0f;
    lvl.addObject(LevelObject{.id = 8, .x = 300.f, .y = 15.f}, true);
    lvl.addObject(LevelObject{.id = 8, .x = 240.f, .y = 108.f, .rotationDeg = 180.f}, true);
    lvl.levelEndX = 560.f;
    lvl.finalize();

    // Sample [160, 210] across 0%, 25%, 50%, 75%, 100%
    auto simOffsets = sampleInteriorTimings(160u, 210u);
    std::vector<AnticipatoryRolloutMetrics> simMetrics;
    for (uint32_t off : simOffsets) {
        std::vector<TickInput> inp = {
            {.tick = off, .isPress = true, .isPlayer2 = false},
            {.tick = off + 11u, .isPress = false, .isPlayer2 = false}
        };
        auto summary = PhysicsSim::simulatePath(lvl, inp, 450u);
        simMetrics.push_back(AnticipatoryRolloutMetrics{
            .survivedTicks = summary.ticksSimulated,
            .horizonTicks = 450u,
            .survivedFullHorizon = summary.survived,
            .startX = 0.f,
            .maxX = summary.maxX,
            .endX = summary.maxX,
            .endY = 15.f,
            .targetYAtEnd = 15.f,
            .nextTargetY = 15.f,
            .minRedClearance = summary.survived ? 20.f : 0.f,
            .escapeProbeSurvived = summary.survived,
            .escapeProbeClearance = summary.survived ? 20.f : 0.f,
            .isCoast = false,
            .pressCount = 1,
            .isDiscreteMode = true,
            .isTimedAction = true,
            .timingOffsetTicks = off,
            .minHoldTicks = 11
        });
    }
    auto dSim = selectBestAnticipatoryOption(simMetrics, 30u);
    // Selected tick must be strictly interior (not the earliest or latest edge)
    EXPECT_TRUE(simOffsets[dSim.bestIndex] > simOffsets.front());
    EXPECT_TRUE(simOffsets[dSim.bestIndex] < simOffsets.back());
    EXPECT_TRUE(simMetrics[dSim.bestIndex].survivedFullHorizon);
}

GDPP_TEST(NoPermanentHoldRewardHackPrefersCleanTaps) {
    // Compare two surviving Cube rollouts over a multi-jump sequence:
    //   0: Permanent HOLD (auto-jumps across landing, lingers airborne)
    //   1: Clean TAPs (2 distinct press+release taps, returns to neutral)
    AnticipatoryRolloutMetrics permHold{
        .survivedTicks = 288,
        .horizonTicks = 288,
        .survivedFullHorizon = true,
        .startX = 0.f,
        .maxX = 370.f,
        .endX = 370.f,
        .endY = 15.f,
        .targetYAtEnd = 15.f,
        .nextTargetY = 15.f,
        .minRedClearance = 20.f,
        .escapeProbeSurvived = true,
        .escapeProbeClearance = 25.f,
        .isCoast = false,
        .pressCount = 1,
        .endsHolding = true,
        .isDiscreteMode = true,
        .idleHoldTicks = 80,
        .autoJumpCount = 1,
        .minHoldTicks = 200
    };
    AnticipatoryRolloutMetrics cleanTaps{
        .survivedTicks = 288,
        .horizonTicks = 288,
        .survivedFullHorizon = true,
        .startX = 0.f,
        .maxX = 370.f,
        .endX = 370.f,
        .endY = 15.f,
        .targetYAtEnd = 15.f,
        .nextTargetY = 15.f,
        .minRedClearance = 20.f,
        .escapeProbeSurvived = true,
        .escapeProbeClearance = 25.f,
        .isCoast = false,
        .pressCount = 2,
        .endsHolding = false,
        .isDiscreteMode = true,
        .idleHoldTicks = 0,
        .autoJumpCount = 0,
        .minHoldTicks = 11
    };

    EXPECT_TRUE(scoreAnticipatoryRollout(cleanTaps) > scoreAnticipatoryRollout(permHold));

    // Releasing back to neutral (0 presses) strictly beats staying stuck holding!
    AnticipatoryRolloutMetrics releaseNeutral{
        .survivedTicks = 288,
        .horizonTicks = 288,
        .survivedFullHorizon = true,
        .startX = 0.f,
        .maxX = 370.f,
        .endX = 370.f,
        .endY = 15.f,
        .targetYAtEnd = 15.f,
        .nextTargetY = 15.f,
        .minRedClearance = 20.f,
        .escapeProbeSurvived = true,
        .escapeProbeClearance = 25.f,
        .isCoast = false,
        .pressCount = 0,
        .isReleaseToNeutral = true,
        .endsHolding = false,
        .isDiscreteMode = true
    };
    AnticipatoryRolloutMetrics lingerCoast = releaseNeutral;
    lingerCoast.isReleaseToNeutral = false;
    lingerCoast.isCoast = true;
    lingerCoast.endsHolding = true;
    lingerCoast.idleHoldTicks = 60;

    EXPECT_TRUE(scoreAnticipatoryRollout(releaseNeutral) > scoreAnticipatoryRollout(lingerCoast));
}

GDPP_TEST(PathfinderTreeMonotonicBestRouteSurvivesRollbackAndVisitedClear) {
    PathfinderTree tree;
    uint32_t root = tree.addNode(0u, 0u, 0.f, 15.f, 0.f, PlayerMode::Cube, false, false, {}, 0.f);
    uint32_t n1 = tree.addNode(
        root, 120u, 155.f, 45.f, 2.f, PlayerMode::Cube, false, false,
        {{.tick = 100u, .isPress = true}, {.tick = 112u, .isPress = false}}, 120.f
    );
    uint32_t n2 = tree.addNode(
        n1, 300u, 388.f, 15.f, 0.f, PlayerMode::Cube, false, false,
        {{.tick = 240u, .isPress = true}, {.tick = 252u, .isPress = false}}, 300.f
    );

    auto reconstructed = tree.reconstructInputs(n2);
    EXPECT_EQ(reconstructed.size(), 4u);
    EXPECT_EQ(reconstructed[0].tick, 100u);
    EXPECT_EQ(reconstructed[3].tick, 252u);

    std::vector<RoutePoint> deepLine = {
        {.tick = 0u, .x = 0.f, .y = 15.f},
        {.tick = 300u, .x = 388.f, .y = 15.f},
        {.tick = 600u, .x = 778.f, .y = 48.f}
    };
    EXPECT_TRUE(tree.recordBestRoute(600u, 778.f, reconstructed, deepLine, false));
    EXPECT_NEAR(tree.bestX(), 778.f, 0.01);
    EXPECT_EQ(tree.bestRoutePoints().size(), 3u);

    // Shorter rollback route must NEVER overwrite bestRoute!
    std::vector<RoutePoint> shorterLine = {
        {.tick = 0u, .x = 0.f, .y = 15.f},
        {.tick = 220u, .x = 285.f, .y = 32.f}
    };
    EXPECT_FALSE(tree.recordBestRoute(220u, 285.f, {}, shorterLine, false));
    EXPECT_NEAR(tree.bestX(), 778.f, 0.01);
    EXPECT_EQ(tree.bestRoutePoints().size(), 3u);
    EXPECT_EQ(tree.bestInputs().size(), 4u);

    // Visited bucketing distinguishes tick/16 and clears only downstream of rollbackTick.
    EXPECT_TRUE(tree.markVisitedIfNew(100u, 120.f, 15.f, 0.f, PlayerMode::Cube, false, false, 10.f));
    EXPECT_FALSE(tree.markVisitedIfNew(104u, 122.f, 15.5f, 0.f, PlayerMode::Cube, false, false, 9.f));
    EXPECT_TRUE(tree.markVisitedIfNew(160u, 122.f, 15.5f, 0.f, PlayerMode::Cube, false, false, 9.f));
    EXPECT_TRUE(tree.markVisitedIfNew(320u, 410.f, 20.f, 0.f, PlayerMode::Cube, false, false, 50.f));

    size_t cleared = tree.clearVisitedAfterTick(200u);
    EXPECT_EQ(cleared, 1u);
    // Downstream bucket (tick 320) is unblocked for re-exploration...
    EXPECT_TRUE(tree.markVisitedIfNew(320u, 410.f, 20.f, 0.f, PlayerMode::Cube, false, false, 5.f));
    // ...upstream bucket (tick 100) stays pruned...
    EXPECT_FALSE(tree.markVisitedIfNew(102u, 121.f, 15.f, 0.f, PlayerMode::Cube, false, false, 8.f));
    // ...and bestRoute remains completely untouched!
    EXPECT_NEAR(tree.bestX(), 778.f, 0.01);
    EXPECT_EQ(tree.bestRoutePoints().size(), 3u);

    // Goal completion always wins over non-goal route.
    EXPECT_TRUE(tree.recordBestRoute(780u, 920.f, reconstructed, deepLine, true));
    EXPECT_TRUE(tree.bestReachedGoal());
    EXPECT_FALSE(tree.recordBestRoute(900u, 1100.f, {}, shorterLine, false));
    EXPECT_TRUE(tree.bestReachedGoal());
}

GDPP_TEST(PathfinderCommitOneThirdAndTriggerDivergenceClamp) {
    // Normal 600-tick lookahead commits ~1/3 (200 ticks, clamped to maxCommitChunk=180).
    EXPECT_EQ(PathfinderTree::computeCommitTick(100u, 700u, 12u, 180u), 280u);
    // 360-tick lookahead commits exact 1/3 (120 ticks).
    EXPECT_EQ(PathfinderTree::computeCommitTick(100u, 460u, 12u, 180u), 220u);
    // Inside Move/Toggle trigger divergence zone, clamp locally to 28 ticks.
    EXPECT_EQ(PathfinderTree::computeCommitTick(100u, 700u, 10u, 28u), 128u);
    // Short survival never overshoots bestSurvivedTick.
    EXPECT_EQ(PathfinderTree::computeCommitTick(100u, 106u, 12u, 180u), 106u);

    ProgressiveRollback rb(ProgressiveRollback::Config{
        .initialFailTicks = 48u,
        .initialNumAwayTicks = 720u,
        .maxNumAwayTicks = 7200u,
        .quickDeathThresholdTicks = 18u,
        .maxRollbacksBeforePause = 5u
    });
    rb.onProgress(600u);
    EXPECT_EQ(rb.trueBestTick(), 600u);

    auto p1 = rb.computeRollback(1u, 600u, 60u);
    EXPECT_EQ(p1.kind, ProgressiveRollback::Kind::RollbackToTick);
    EXPECT_EQ(p1.targetTick, 552u);
    EXPECT_FALSE(p1.forceStartFastForward);

    // Rate-limited on same render frame.
    auto blocked = rb.computeRollback(1u, 552u, 5u);
    EXPECT_EQ(blocked.kind, ProgressiveRollback::Kind::RateLimitedThisFrame);

    // Two consecutive quick deaths escalate to 0% fast-forward fallback.
    auto p2 = rb.computeRollback(2u, 600u, 8u);
    EXPECT_EQ(p2.kind, ProgressiveRollback::Kind::RollbackToTick);
    EXPECT_FALSE(p2.forceStartFastForward);
    auto p3 = rb.computeRollback(3u, 600u, 6u);
    EXPECT_EQ(p3.kind, ProgressiveRollback::Kind::RollbackToTick);
    EXPECT_TRUE(p3.forceStartFastForward);

    // Expanding fail window pushes further back on subsequent rollbacks.
    EXPECT_TRUE(p3.failWindow > p1.failWindow);

    // Progress resets fail window & rollback-since-progress counter.
    rb.onProgress(700u);
    EXPECT_EQ(rb.failWindowTicks(), 48u);

    // Exhausting maxRollbacksBeforePause returns PauseForInspection (never quits!).
    for (uint64_t f = 10u; f < 15u; ++f) {
        auto pn = rb.computeRollback(f, 700u, 40u);
        EXPECT_EQ(pn.kind, ProgressiveRollback::Kind::RollbackToTick);
    }
    auto stalled = rb.computeRollback(20u, 700u, 40u);
    EXPECT_EQ(stalled.kind, ProgressiveRollback::Kind::PauseForInspection);
    EXPECT_TRUE(rb.isStalled());

    rb.resumeFromPause();
    EXPECT_FALSE(rb.isStalled());
    auto afterResume = rb.computeRollback(21u, 700u, 40u);
    EXPECT_EQ(afterResume.kind, ProgressiveRollback::Kind::RollbackToTick);
}
