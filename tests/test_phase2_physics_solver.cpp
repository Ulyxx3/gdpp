#include "TestFramework.hpp"

#include "core/LevelData.hpp"
#include "core/PathProvider.hpp"
#include "core/PhysicsSim.hpp"
#include "core/WindowAnalyzer.hpp"

#include <cmath>

using namespace gdpp::core;

namespace {

    LevelObject makeObj(int32_t id, float x, float y) {
        LevelObject o;
        o.id = id;
        o.x = x;
        o.y = y;
        return o;
    }

} // namespace

GDPP_TEST(CubeClearsClassicTripleSpike) {
    LevelData level;
    // Classic triple spike at x = 300, 330, 360 sitting on ground (y = 0, spike center y = 15)
    level.addObject(makeObj(8, 300.f, 15.f));
    level.addObject(makeObj(8, 330.f, 15.f));
    level.addObject(makeObj(8, 360.f, 15.f));
    level.levelEndX = 520.f;
    level.finalize();

    // Verify shrunk hazard hitbox (NOT 30x30).
    EXPECT_EQ(level.objects.size(), 3u);
    EXPECT_NEAR(level.objects[0].hitboxW, 6.f, 1e-4);
    EXPECT_NEAR(level.objects[0].hitboxH, 12.f, 1e-4);

    // Doing nothing must die on the first spike.
    auto walkSummary = PhysicsSim::simulatePath(level, {});
    EXPECT_FALSE(walkSummary.survived);

    // A well-timed normal 1x cube jump clears all three spikes cleanly.
    // Exact 240 TPS safe takeoff window for classic 300/330/360 triple spike is ticks [207..210].
    std::vector<TickInput> inputs = {
        TickInput{.tick = 208, .isPress = true, .isPlayer2 = false},
        TickInput{.tick = 225, .isPress = false, .isPlayer2 = false}
    };
    auto jumpSummary = PhysicsSim::simulatePath(level, inputs);
    EXPECT_TRUE(jumpSummary.survived);
    EXPECT_TRUE(jumpSummary.reachedGoal);
}

GDPP_TEST(SolidYellowRedBlueCollisionRules) {
    LevelData level;
    // Elevated solid block sitting at x=240..270, y=0..30 (center y=15)
    level.addObject(makeObj(1, 255.f, 15.f));
    level.levelEndX = 400.f;
    level.finalize();

    // Running straight into the side crashes yellow inner hitbox into red inner solid.
    auto crash = PhysicsSim::simulatePath(level, {});
    EXPECT_FALSE(crash.survived);

    // Jumping onto the blue outer top surface lands safely and walks across.
    std::vector<TickInput> landInputs = {
        TickInput{.tick = 155, .isPress = true, .isPlayer2 = false},
        TickInput{.tick = 175, .isPress = false, .isPlayer2 = false}
    };
    auto land = PhysicsSim::simulatePath(level, landInputs);
    EXPECT_TRUE(land.survived);
    EXPECT_TRUE(land.reachedGoal);
}

GDPP_TEST(MiniVsNormalWaveSlope) {
    LevelData normalLevel;
    normalLevel.header.startMode = PlayerMode::Wave;
    normalLevel.header.startMini = false;
    normalLevel.levelEndX = 1000.f;
    normalLevel.finalize();

    SimState sNormal = PhysicsSim::makeInitialState(normalLevel);
    sNormal.y = 100.f;
    float x0 = sNormal.x;
    float y0 = sNormal.y;
    for (int i = 0; i < 20; ++i) {
        PhysicsSim::step(sNormal, normalLevel, true);
    }
    float normalSlope = (sNormal.y - y0) / (sNormal.x - x0);
    EXPECT_NEAR(normalSlope, 1.0f, 1e-3);

    LevelData miniLevel = normalLevel;
    miniLevel.header.startMini = true;
    SimState sMini = PhysicsSim::makeInitialState(miniLevel);
    sMini.y = 100.f;
    float mx0 = sMini.x;
    float my0 = sMini.y;
    for (int i = 0; i < 20; ++i) {
        PhysicsSim::step(sMini, miniLevel, true);
    }
    float miniSlope = (sMini.y - my0) / (sMini.x - mx0);
    EXPECT_NEAR(miniSlope, 2.0f, 1e-3);
}

GDPP_TEST(OrbRequiresFreshPressAndSingleUse) {
    LevelData level;
    // Place yellow orb directly ahead of airborne player at x=60, y=55.
    level.addObject(makeObj(36, 60.f, 55.f));
    level.levelEndX = 300.f;
    level.finalize();

    // Case 1: Holding continuously before reaching orb does NOT trigger it.
    SimState held = PhysicsSim::makeInitialState(level);
    held.x = 40.f;
    held.y = 55.f;
    held.vy = -1.f;
    held.isOnGround = false;
    held.wasHolding = true; // Already held down prior to entering orb.
    for (int i = 0; i < 20; ++i) {
        PhysicsSim::step(held, level, true);
    }
    EXPECT_FALSE(held.hasUsedObject(0));

    // Case 2: Fresh press inside orb radius triggers yellow orb impulse ONCE.
    SimState fresh = PhysicsSim::makeInitialState(level);
    fresh.x = 55.f;
    fresh.y = 55.f;
    fresh.vy = -1.f;
    fresh.isOnGround = false;
    fresh.wasHolding = false;
    PhysicsSim::step(fresh, level, true);
    EXPECT_TRUE(fresh.hasUsedObject(0));
    EXPECT_TRUE(fresh.vy > 8.f);

    float vyAfterFirst = fresh.vy;
    // Second fresh press inside same orb radius must NOT re-trigger.
    fresh.wasHolding = false;
    PhysicsSim::step(fresh, level, true);
    EXPECT_TRUE(fresh.vy < vyAfterFirst);
}

GDPP_TEST(UpsideDownGravityAndPads) {
    LevelData level;
    level.addObject(makeObj(67, 40.f, 15.f));  // Blue pad flips gravity upside down.
    level.addObject(makeObj(35, 160.f, 285.f)); // Yellow pad on ceiling launches downward when flipped.
    level.levelEndX = 400.f;
    level.finalize();

    SimState s = PhysicsSim::makeInitialState(level);
    s.x = 30.f;
    s.y = 15.f;
    PhysicsSim::step(s, level, false);
    PhysicsSim::step(s, level, false);
    EXPECT_TRUE(s.isUpsideDown);
    EXPECT_TRUE(s.vy > 0.f);

    // Move right under the upside-down yellow pad at ceiling.
    s.x = 158.f;
    s.y = 285.f;
    s.vy = 0.f;
    PhysicsSim::step(s, level, false);
    EXPECT_TRUE(s.isUpsideDown);
    EXPECT_TRUE(s.vy < -10.f);
}

GDPP_TEST(LevelDataParsesCompressedLevelString) {
    // Header: Cube (kA2,0), 2x Fast speed (kA4,2), mini=0, flipped=0
    // Objects: solid block (1), spike (8) in group 3, yellow orb (36), ship portal (13), Move trigger (901) moving group 3 by (+10,+30)
    const std::string raw =
        "kS38,1,kA2,0,kA4,2,kA3,0,kA11,0;"
        "1,1,2,150,3,15;"
        "1,8,2,300,3,15,57,3;"
        "1,36,2,420,3,60;"
        "1,13,2,540,3,75;"
        "1,901,2,250,3,100,51,3,28,10,29,30,10,0;";

#ifdef GDPP_HAS_ZLIB
    auto encoded = LevelData::gzipAndBase64UrlEncode(raw);
    EXPECT_TRUE(encoded.has_value());

    LevelData parsed;
    auto res = parsed.parseLevelString(*encoded);
    EXPECT_TRUE(res.ok);
#else
    LevelData parsed;
    auto res = parsed.parseDecompressed(raw);
    EXPECT_TRUE(res.ok);
#endif

    EXPECT_EQ(parsed.header.startMode, PlayerMode::Cube);
    EXPECT_NEAR(parsed.header.startSpeedMult, 2.0f, 1e-4);
    EXPECT_EQ(parsed.objects.size(), 4u);
    EXPECT_EQ(parsed.moveTriggers.size(), 1u);

    // Verify shrunk spike hitbox
    EXPECT_EQ(parsed.objects[1].category, ObjectCategory::Hazard);
    EXPECT_NEAR(parsed.objects[1].hitboxW, 6.f, 1e-4);
    EXPECT_NEAR(parsed.objects[1].hitboxH, 12.f, 1e-4);

    // Verify deterministic Move trigger before and after triggerX=250
    auto trBefore = parsed.evaluateObjectTransform(parsed.objects[1], 200.f, 0.5);
    EXPECT_NEAR(trBefore.dx, 0.f, 1e-4);
    EXPECT_NEAR(trBefore.dy, 0.f, 1e-4);

    auto trAfter = parsed.evaluateObjectTransform(parsed.objects[1], 280.f, 0.8);
    EXPECT_NEAR(trAfter.dx, 10.f, 1e-4);
    EXPECT_NEAR(trAfter.dy, 30.f, 1e-4);
}

GDPP_TEST(BeamSearchSolvesMultiGamemodeCourseWithinHumanLimits) {
    LevelData level;
    // Cube single spike -> double spike -> wave portal -> wave corridor -> ship portal
    level.addObject(makeObj(8, 270.f, 15.f));
    level.addObject(makeObj(8, 480.f, 15.f));
    level.addObject(makeObj(8, 510.f, 15.f));
    level.addObject(makeObj(660, 680.f, 60.f)); // Wave portal
    // Wave corridor hazards leaving a comfortable diagonal lane
    level.addObject(makeObj(1, 840.f, 255.f));
    level.addObject(makeObj(1, 840.f, 15.f));
    level.addObject(makeObj(13, 980.f, 150.f)); // Ship portal
    level.addObject(makeObj(88, 1140.f, 40.f)); // Low sawblade
    level.levelEndX = 1280.f;
    level.finalize();

    SolverConfig cfg;
    cfg.beamWidth = 96;
    cfg.fineStepTicks = 3;
    cfg.coarseStepTicks = 6;
    cfg.maxNodeExpansions = 80000;
    cfg.timeBudgetSec = 5.0;

    BeamSearchSolver solver(cfg);
    auto res = solver.computePath(level);
    EXPECT_TRUE(res.solved);
    EXPECT_FALSE(res.inhumanFlag);
    EXPECT_NEAR(res.progressReached, 1.0f, 1e-3);

    // Re-simulate the returned inputs directly to guarantee path validity.
    auto check = PhysicsSim::simulatePath(level, res.inputs);
    EXPECT_TRUE(check.survived);
    EXPECT_TRUE(check.reachedGoal);
}

GDPP_TEST(BeamSearchFlagsInhumanWhenForced) {
    LevelData level;
    // Force two rapid clicks with ultra-strict human constraints so only inhuman branch can survive.
    level.addObject(makeObj(8, 180.f, 15.f));
    level.addObject(makeObj(8, 340.f, 15.f));
    level.levelEndX = 480.f;
    level.finalize();

    SolverConfig cfg;
    cfg.beamWidth = 64;
    cfg.fineStepTicks = 3;
    cfg.coarseStepTicks = 6;
    cfg.human.maxSustainedCps = 1.0f; // Artificially impossible for two jumps ~0.5s apart.
    cfg.human.maxBurstCps = 1.0f;
    cfg.human.minHoldTicks = 120;
    cfg.human.minReleaseTicks = 120;

    BeamSearchSolver solver(cfg);
    auto res = solver.computePath(level);
    EXPECT_TRUE(res.solved);
    EXPECT_TRUE(res.inhumanFlag);
}

GDPP_TEST(ReplayPathProviderParsesGdrAndNandlJson) {
    const std::string gdr = R"({
        "framerate": 60,
        "inputs": [
            {"frame": 10, "btn": 1, "down": true, "2p": false},
            {"frame": 20, "btn": 1, "down": false, "2p": false},
            {"frame": 25, "btn": 2, "down": true, "2p": false}
        ]
    })";
    std::string err;
    auto gdrProv = ReplayPathProvider::fromGdrJson(gdr, &err);
    EXPECT_TRUE(gdrProv.valid());
    EXPECT_EQ(gdrProv.inputs().size(), 2u); // btn=2 ignored
    EXPECT_EQ(gdrProv.inputs()[0].tick, 40u); // 10 * (240/60)
    EXPECT_TRUE(gdrProv.inputs()[0].isPress);
    EXPECT_EQ(gdrProv.inputs()[1].tick, 80u);
    EXPECT_FALSE(gdrProv.inputs()[1].isPress);

    const std::string nandl = R"({
        "tps": 120,
        "actions": [
            {"tick": 50, "press": true},
            {"tick": 60, "press": false}
        ]
    })";
    auto nandlProv = ReplayPathProvider::fromNandlOrFwcJson(nandl, &err);
    EXPECT_TRUE(nandlProv.valid());
    EXPECT_EQ(nandlProv.inputs().size(), 2u);
    EXPECT_EQ(nandlProv.inputs()[0].tick, 100u); // 50 * (240/120)
    EXPECT_EQ(nandlProv.inputs()[1].tick, 120u);
}

GDPP_TEST(WindowAnalyzerMeasuresTightVsWideWindowsAndCps) {
    // Wide jump: single spike in the middle of open ground
    LevelData wideLevel;
    wideLevel.addObject(makeObj(8, 300.f, 15.f));
    wideLevel.levelEndX = 520.f;
    wideLevel.finalize();

    // Tight jump: classic triple spike (exact ~4-tick window at 240 TPS)
    LevelData tightLevel;
    tightLevel.addObject(makeObj(8, 300.f, 15.f));
    tightLevel.addObject(makeObj(8, 330.f, 15.f));
    tightLevel.addObject(makeObj(8, 360.f, 15.f));
    tightLevel.levelEndX = 520.f;
    tightLevel.finalize();

    std::vector<TickInput> singleJump = {
        TickInput{.tick = 208, .isPress = true, .isPlayer2 = false},
        TickInput{.tick = 225, .isPress = false, .isPlayer2 = false}
    };

    WindowAnalyzerConfig cfg;
    cfg.maxPerturbTicks = 48;
    cfg.lookaheadTicks = 240;
    WindowAnalyzer analyzer(cfg);

    auto wideRes = analyzer.analyze(wideLevel, singleJump);
    auto tightRes = analyzer.analyze(tightLevel, singleJump);

    EXPECT_TRUE(wideRes.baselineSurvived);
    EXPECT_TRUE(tightRes.baselineSurvived);
    EXPECT_EQ(wideRes.actions.size(), 2u);
    EXPECT_EQ(tightRes.actions.size(), 2u);
    EXPECT_TRUE(tightRes.actions[0].windowTicks < wideRes.actions[0].windowTicks);
    EXPECT_TRUE(wideRes.actions[0].windowMs > 0.f);

    // Rapid CPS burst test on open level
    LevelData openLevel;
    openLevel.levelEndX = 800.f;
    openLevel.finalize();
    std::vector<TickInput> burst;
    for (uint32_t k = 0; k < 6; ++k) {
        burst.push_back(TickInput{.tick = 20u + k * 24u, .isPress = true}); // 10 CPS
        burst.push_back(TickInput{.tick = 30u + k * 24u, .isPress = false});
    }
    auto burstRes = analyzer.analyze(openLevel, burst);
    // 6 presses over a 0.5s span -> 6.0 CPS in the proper 1.0s presses-only sliding window (no doubling)
    EXPECT_TRUE(burstRes.peakCps >= 6.0f && burstRes.peakCps <= 7.0f);
}
