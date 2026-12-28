#include "TestFramework.hpp"

#include "core/LevelData.hpp"
#include "core/PathProvider.hpp"
#include "core/SessionManager.hpp"
#include "core/StrainEngine.hpp"
#include "core/WindowAnalyzer.hpp"

#include <cmath>
#include <numeric>

using namespace gdpp::core;

namespace {

    std::vector<ActionWindow> makeUniformActions(
        uint32_t count,
        uint16_t windowTicks,
        float localCps,
        uint32_t tickStep,
        PlayerMode mode,
        float speedMult,
        bool withTransitions
    ) {
        std::vector<ActionWindow> out;
        out.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            out.push_back(ActionWindow{
                .tick = i * tickStep,
                .xPos = static_cast<float>(i) * 100.f,
                .isPress = true,
                .windowTicks = windowTicks,
                .windowMs = static_cast<float>(windowTicks) * static_cast<float>(1000.0 / PHYSICS_TPS),
                .localCps = localCps,
                .mode = mode,
                .speedMult = speedMult,
                .isTransition = withTransitions && (i % 15u == 0u),
                .strainValue = 0.f
            });
        }
        return out;
    }

    bool allFinite(LevelDifficultyProfile const& p) {
        if (!std::isfinite(p.starRating) || !std::isfinite(p.maxPP) ||
            !std::isfinite(p.peakStrain) || !std::isfinite(p.peakCps)) {
            return false;
        }
        for (auto const& b : p.curve) {
            if (!std::isfinite(b.strain) || !std::isfinite(b.ppWeight) ||
                !std::isfinite(b.peakCps) || !std::isfinite(b.progressPct)) {
                return false;
            }
        }
        for (auto const& cp : p.chokePoints) {
            if (!std::isfinite(cp.peakStrain) || !std::isfinite(cp.ppWeight) ||
                !std::isfinite(cp.startX) || !std::isfinite(cp.endX)) {
                return false;
            }
        }
        return true;
    }

    float sumWeights(LevelDifficultyProfile const& p) {
        float total = 0.f;
        for (auto const& b : p.curve) {
            total += b.ppWeight;
        }
        return total;
    }

} // namespace

GDPP_TEST(StarRatingAndMaxPPMonotonicAcrossTiers) {
    StrainEngine engine;

    auto easy = engine.computeProfile(
        makeUniformActions(40, 28, 1.5f, 156, PlayerMode::Cube, 1.0f, false),
        StrainProfileMeta{.levelId = 1, .levelVersion = 1, .levelLengthX = 4000.f}
    );
    auto medium = engine.computeProfile(
        makeUniformActions(80, 14, 3.0f, 84, PlayerMode::Ship, 1.0f, false),
        StrainProfileMeta{.levelId = 2, .levelVersion = 1, .levelLengthX = 8000.f}
    );
    auto hard = engine.computeProfile(
        makeUniformActions(120, 6, 5.5f, 43, PlayerMode::Ship, 2.0f, true),
        StrainProfileMeta{.levelId = 3, .levelVersion = 1, .levelLengthX = 12000.f}
    );
    auto extreme = engine.computeProfile(
        makeUniformActions(180, 2, 9.5f, 26, PlayerMode::Wave, 3.0f, true),
        StrainProfileMeta{.levelId = 4, .levelVersion = 1, .levelLengthX = 18000.f}
    );

    EXPECT_TRUE(allFinite(easy));
    EXPECT_TRUE(allFinite(medium));
    EXPECT_TRUE(allFinite(hard));
    EXPECT_TRUE(allFinite(extreme));

    EXPECT_TRUE(easy.starRating < medium.starRating);
    EXPECT_TRUE(medium.starRating < hard.starRating);
    EXPECT_TRUE(hard.starRating < extreme.starRating);

    EXPECT_TRUE(easy.maxPP < medium.maxPP);
    EXPECT_TRUE(medium.maxPP < hard.maxPP);
    EXPECT_TRUE(hard.maxPP < extreme.maxPP);

    // Calibrated osu!-inspired sanity bands (~1200 PP Top-1 ceiling)
    EXPECT_TRUE(easy.starRating >= 1.2f && easy.starRating <= 3.0f);
    EXPECT_TRUE(hard.starRating >= 4.0f && hard.starRating <= 7.0f);
    EXPECT_TRUE(extreme.starRating >= 9.0f && extreme.starRating <= 14.0f);
    EXPECT_TRUE(easy.maxPP >= 15.f && easy.maxPP <= 90.f);
    EXPECT_TRUE(extreme.maxPP >= 750.f && extreme.maxPP <= 1250.f);
    EXPECT_EQ(extreme.schemaVersion, PROFILE_SCHEMA_VERSION);
    EXPECT_TRUE(!extreme.scannedInputs.empty());
}

GDPP_TEST(IsolatedTightChokePointTaggedAndWeighted) {
    StrainEngine engine;
    std::vector<ActionWindow> actions;
    for (uint32_t i = 0; i < 60; ++i) {
        const bool isChoke = (i == 35);
        actions.push_back(ActionWindow{
            .tick = i * 90u,
            .xPos = static_cast<float>(i) * 100.f,
            .isPress = true,
            .windowTicks = static_cast<uint16_t>(isChoke ? 1 : 28),
            .windowMs = static_cast<float>(isChoke ? 1 : 28) * (1000.f / 240.f),
            .localCps = isChoke ? 4.5f : 2.0f,
            .mode = PlayerMode::Cube,
            .speedMult = 1.0f,
            .isTransition = false
        });
    }

    auto profile = engine.computeProfile(
        actions,
        StrainProfileMeta{.levelId = 10, .levelVersion = 1, .levelLengthX = 6000.f}
    );

    EXPECT_TRUE(allFinite(profile));
    EXPECT_TRUE(!profile.chokePoints.empty());
    EXPECT_NEAR(sumWeights(profile), profile.maxPP, 0.5f);

    // The choke point near x=3500 (~58%) should be tagged and hold disproportionate PP weight
    bool foundMidChoke = false;
    for (auto const& cp : profile.chokePoints) {
        if (cp.peakX >= 3300.f && cp.peakX <= 3800.f) {
            foundMidChoke = true;
            EXPECT_EQ(cp.minWindowTicks, static_cast<uint16_t>(1));
            EXPECT_TRUE(cp.ppWeight > profile.maxPP * 0.20f);
        }
    }
    EXPECT_TRUE(foundMidChoke);
}

GDPP_TEST(GapOnlyScoringIgnoresCpsInflation) {
    StrainEngine engine;

    // Identical gap window (12t) at 3 CPS vs 18 CPS:
    // computeActionInjection MUST be identical regardless of localCps,
    // and spamBucketCount MUST stay 0 in gap-only mode.
    ActionWindow lowCpsAction{
        .tick = 100, .xPos = 500.f, .isPress = true, .windowTicks = 12,
        .windowMs = 50.f, .localCps = 3.0f, .mode = PlayerMode::Wave, .speedMult = 2.0f
    };
    ActionWindow highCpsAction = lowCpsAction;
    highCpsAction.localCps = 18.0f;
    EXPECT_NEAR(
        engine.computeActionInjection(lowCpsAction),
        engine.computeActionInjection(highCpsAction),
        1e-5f
    );

    auto wideLow = engine.computeProfile(
        makeUniformActions(100, 12, 3.0f, 80, PlayerMode::Wave, 2.0f, false),
        StrainProfileMeta{.levelId = 20, .levelVersion = 1, .levelLengthX = 12000.f}
    );
    auto wideHigh = engine.computeProfile(
        makeUniformActions(300, 12, 18.0f, 16, PlayerMode::Wave, 2.0f, false),
        StrainProfileMeta{.levelId = 21, .levelVersion = 1, .levelLengthX = 12000.f}
    );

    EXPECT_EQ(wideLow.spamBucketCount, 0u);
    EXPECT_EQ(wideHigh.spamBucketCount, 0u);
    EXPECT_TRUE(wideHigh.maxPP < 180.f);
}

GDPP_TEST(EdgeCasesEmptyAndSingleActionNoNaN) {
    StrainEngine engine;

    // Auto / 0-action level
    auto emptyProfile = engine.computeProfile(
        {},
        StrainProfileMeta{.levelId = 99, .levelVersion = 1, .levelLengthX = 1000.f}
    );
    EXPECT_TRUE(allFinite(emptyProfile));
    EXPECT_EQ(emptyProfile.curve.size(), 100u);
    EXPECT_NEAR(emptyProfile.starRating, 0.f, 1e-5);
    EXPECT_NEAR(emptyProfile.maxPP, 0.f, 1e-5);
    EXPECT_EQ(emptyProfile.chokePoints.size(), 0u);
    EXPECT_NEAR(sumWeights(emptyProfile), 0.f, 1e-5);

    // Single-action level
    std::vector<ActionWindow> single = {
        ActionWindow{
            .tick = 120,
            .xPos = 250.f,
            .isPress = true,
            .windowTicks = 5,
            .windowMs = 20.8f,
            .localCps = 1.0f,
            .mode = PlayerMode::Cube,
            .speedMult = 1.0f,
            .isTransition = false
        }
    };
    auto singleProfile = engine.computeProfile(
        single,
        StrainProfileMeta{.levelId = 100, .levelVersion = 2, .levelLengthX = 500.f}
    );
    EXPECT_TRUE(allFinite(singleProfile));
    EXPECT_EQ(singleProfile.curve.size(), 100u);
    EXPECT_TRUE(singleProfile.starRating > 0.f);
    EXPECT_TRUE(singleProfile.maxPP > 0.f);
    EXPECT_NEAR(sumWeights(singleProfile), singleProfile.maxPP, 0.5f);
}

GDPP_TEST(EndToEndPipelineLevelToDifficultyProfile) {
    LevelData level;
    auto mk = [](int32_t id, float x, float y) {
        LevelObject o; o.id = id; o.x = x; o.y = y; return o;
    };
    level.addObject(mk(8, 270.f, 15.f));
    level.addObject(mk(8, 480.f, 15.f));
    level.addObject(mk(8, 510.f, 15.f));
    level.addObject(mk(660, 680.f, 60.f)); // Wave portal
    level.addObject(mk(1, 840.f, 255.f));
    level.addObject(mk(1, 840.f, 15.f));
    level.addObject(mk(13, 980.f, 150.f)); // Ship portal
    level.addObject(mk(88, 1140.f, 40.f)); // Low sawblade
    level.levelEndX = 1280.f;
    level.finalize();

    BeamSearchSolver solver;
    auto pathRes = solver.computePath(level);
    EXPECT_TRUE(pathRes.solved);

    WindowAnalyzer analyzer;
    auto winRes = analyzer.analyze(level, pathRes.inputs);
    EXPECT_TRUE(winRes.baselineSurvived);
    EXPECT_TRUE(!winRes.actions.empty());

    StrainEngine strain;
    StrainProfileMeta meta{
        .levelId = 777,
        .levelVersion = 3,
        .levelLengthX = level.levelEndX,
        .usedMacroFallback = pathRes.usedMacroFallback,
        .inhumanFlag = pathRes.inhumanFlag,
        .solverConfidence = pathRes.confidence
    };
    auto profile = strain.computeProfile(winRes.actions, meta);
    EXPECT_TRUE(allFinite(profile));
    EXPECT_EQ(profile.curve.size(), 100u);
    EXPECT_TRUE(profile.starRating > 0.f);
    EXPECT_TRUE(profile.maxPP > 0.f);
    EXPECT_NEAR(sumWeights(profile), profile.maxPP, 0.5f);

    // Verify SessionManager caches and hydrates curve-bucket sections automatically
    SessionManager mgr;
    mgr.cacheProfile(profile);
    auto fetched = mgr.getCachedProfile(777, 3);
    EXPECT_TRUE(fetched.has_value());
    mgr.beginSession(777, 3);
    EXPECT_EQ(mgr.state().sections.size(), 100u);
    EXPECT_NEAR(mgr.state().maxPossiblePP, profile.maxPP, 1e-3);
}

GDPP_TEST(GeometricFallbackProducesCurveOnTriggerBlockedLevel) {
    LevelData level;
    auto mk = [](int32_t id, float x, float y) {
        LevelObject o; o.id = id; o.x = x; o.y = y; return o;
    };

    // Unsolvable solid wall at x=120 blocking autonomous Beam Search
    for (float y = 15.f; y <= 255.f; y += 30.f) {
        level.addObject(mk(1, 120.f, y));
    }

    // Followed by portals, orbs, tight triple spikes, and a high-altitude (y=600) wave corridor
    level.addObject(mk(202, 260.f, 45.f)); // 2x speed portal
    level.addObject(mk(36, 360.f, 60.f));  // Yellow orb
    level.addObject(mk(8, 390.f, 15.f));   // Tight hazard next to orb
    level.addObject(mk(8, 560.f, 15.f));   // Triple spike cluster
    level.addObject(mk(8, 590.f, 15.f));
    level.addObject(mk(8, 620.f, 15.f));
    level.addObject(mk(660, 760.f, 600.f)); // High-altitude wave portal
    level.addObject(mk(203, 790.f, 600.f)); // 3x speed portal
    level.addObject(mk(8, 920.f, 635.f));
    level.addObject(mk(8, 920.f, 565.f));
    level.addObject(mk(8, 1020.f, 635.f));
    level.addObject(mk(8, 1020.f, 565.f));
    level.levelEndX = 1200.f;
    level.finalize();

    // Confirm autonomous solver cannot pass the trigger-gated wall, then fallback produces a full curve.
    BeamSearchSolver solver;
    auto pathRes = solver.computePath(level);
    EXPECT_FALSE(pathRes.solved);

    WindowAnalyzer analyzer;
    auto fallbackRes = analyzer.analyzeGeometricFallback(level, 0.f);
    EXPECT_TRUE(!fallbackRes.actions.empty());
    EXPECT_TRUE(fallbackRes.peakCps > 0.f);

    StrainEngine strain;
    StrainProfileMeta meta{
        .levelId = 58225929, // Leyak
        .levelVersion = 1,
        .levelLengthX = level.levelEndX,
        .usedMacroFallback = false,
        .inhumanFlag = false,
        .solverConfidence = "estimated"
    };
    auto profile = strain.computeProfile(fallbackRes.actions, meta);
    EXPECT_TRUE(allFinite(profile));
    EXPECT_EQ(profile.curve.size(), 100u);
    EXPECT_TRUE(profile.starRating > 0.f);
    EXPECT_TRUE(profile.maxPP > 0.f);
    EXPECT_TRUE(profile.peakStrain > 0.f);
    EXPECT_TRUE(!profile.chokePoints.empty());
    EXPECT_NEAR(sumWeights(profile), profile.maxPP, 0.5f);
}

GDPP_TEST(PrecisionGapsDominateOverForgivingSpam) {
    StrainEngine engine;

    // Exact same high CPS (12 CPS, 20-tick spacing):
    // Leyak-like forgiving spam (wide 12-tick windows) vs Fiberglass-like precision spam (tight 2-tick windows)
    auto forgivingSpam = engine.computeProfile(
        makeUniformActions(220, 12, 12.0f, 20, PlayerMode::Wave, 2.0f, true),
        StrainProfileMeta{.levelId = 58225929, .levelVersion = 1, .starsCount = 10, .levelLengthX = 12000.f}
    );
    auto precisionSpam = engine.computeProfile(
        makeUniformActions(220, 2, 12.0f, 20, PlayerMode::Wave, 2.0f, true),
        StrainProfileMeta{.levelId = 99999901, .levelVersion = 1, .starsCount = 10, .levelLengthX = 12000.f}
    );

    EXPECT_TRUE(allFinite(forgivingSpam));
    EXPECT_TRUE(allFinite(precisionSpam));
    EXPECT_TRUE(forgivingSpam.maxPP < 250.f);
    EXPECT_TRUE(precisionSpam.starRating > forgivingSpam.starRating * 2.0f);
    EXPECT_TRUE(precisionSpam.maxPP > forgivingSpam.maxPP * 4.0f);

    // Top-1 Grief-like benchmark (1-2t, 11 CPS): capped cleanly near ~1100-1235 PP
    std::vector<ActionWindow> griefActions;
    griefActions.reserve(260);
    for (uint32_t i = 0; i < 260; ++i) {
        const uint16_t winT = (i % 3u == 0u) ? 1 : 2;
        griefActions.push_back(ActionWindow{
            .tick = i * 22u,
            .xPos = static_cast<float>(i) * (12000.f / 260.f),
            .isPress = true,
            .windowTicks = winT,
            .windowMs = static_cast<float>(winT) * static_cast<float>(1000.0 / PHYSICS_TPS),
            .localCps = 11.0f,
            .mode = PlayerMode::Wave,
            .speedMult = 3.0f,
            .isTransition = (i % 10u == 0u)
        });
    }
    auto grief = engine.computeProfile(
        griefActions,
        StrainProfileMeta{.levelId = 99999902, .levelVersion = 1, .starsCount = 10, .levelLengthX = 12000.f}
    );
    EXPECT_TRUE(allFinite(grief));
    EXPECT_TRUE(grief.maxPP >= 1000.f && grief.maxPP <= 1235.f);
    EXPECT_TRUE(grief.starRating >= 11.0f && grief.starRating <= 14.5f);
}

GDPP_TEST(SanitizeTickInputsAndEditedFallback) {
    // Unsorted with release-before-press, duplicate press, and same-tick cancel pair
    std::vector<TickInput> messy = {
        TickInput{.tick = 200, .isPress = false, .isPlayer2 = false},
        TickInput{.tick = 10, .isPress = false, .isPlayer2 = false},  // invalid release before press
        TickInput{.tick = 100, .isPress = true, .isPlayer2 = false},
        TickInput{.tick = 120, .isPress = true, .isPlayer2 = false},  // duplicate press while holding
        TickInput{.tick = 300, .isPress = true, .isPlayer2 = false},
        TickInput{.tick = 300, .isPress = false, .isPlayer2 = false}  // zero-tick same-frame cancel
    };

    auto clean = sanitizeTickInputs(messy);
    EXPECT_EQ(clean.size(), 2u);
    EXPECT_EQ(clean[0].tick, 100u);
    EXPECT_TRUE(clean[0].isPress);
    EXPECT_EQ(clean[1].tick, 200u);
    EXPECT_FALSE(clean[1].isPress);

    // Trigger-blocked level: edited fallback must map all post-death presses across X cleanly
    LevelData level;
    auto mk = [](int32_t id, float x, float y) {
        LevelObject o; o.id = id; o.x = x; o.y = y; return o;
    };
    for (float y = 15.f; y <= 255.f; y += 30.f) level.addObject(mk(1, 120.f, y));
    level.addObject(mk(202, 260.f, 45.f)); // 2x speed portal
    level.addObject(mk(8, 500.f, 120.f));
    level.addObject(mk(8, 500.f, 170.f));
    level.levelEndX = 1200.f;
    level.finalize();

    std::vector<TickInput> edited = {
        TickInput{.tick = 120, .isPress = true, .isPlayer2 = false},
        TickInput{.tick = 135, .isPress = false, .isPlayer2 = false},
        TickInput{.tick = 240, .isPress = true, .isPlayer2 = false},
        TickInput{.tick = 255, .isPress = false, .isPlayer2 = false},
        TickInput{.tick = 360, .isPress = true, .isPlayer2 = false},
        TickInput{.tick = 375, .isPress = false, .isPlayer2 = false}
    };

    WindowAnalyzer analyzer;
    auto fb = analyzer.analyzeEditedInputsFallback(level, edited, 0.f);
    EXPECT_EQ(fb.actions.size(), 3u);
    EXPECT_TRUE(fb.actions[2].xPos > fb.actions[0].xPos);
    EXPECT_TRUE(fb.tightestWindowTicks >= 1u);
}

GDPP_TEST(GdrExportRoundTripsThroughReplayProvider) {
    std::vector<TickInput> original = {
        TickInput{.tick = 42, .isPress = true, .isPlayer2 = false},
        TickInput{.tick = 68, .isPress = false, .isPlayer2 = false},
        TickInput{.tick = 120, .isPress = true, .isPlayer2 = true},
        TickInput{.tick = 155, .isPress = false, .isPlayer2 = true},
        TickInput{.tick = 240, .isPress = true, .isPlayer2 = false},
        TickInput{.tick = 264, .isPress = false, .isPlayer2 = false}
    };

    std::string gdr = ReplayPathProvider::toGdrJson(original, "Leyak \"Test\"", 58225929, PHYSICS_TPS);
    std::string err;
    auto loaded = ReplayPathProvider::fromGdrJson(gdr, &err);
    EXPECT_TRUE(loaded.valid());
    EXPECT_EQ(loaded.inputs().size(), original.size());

    for (size_t i = 0; i < original.size(); ++i) {
        EXPECT_EQ(loaded.inputs()[i].tick, original[i].tick);
        EXPECT_EQ(loaded.inputs()[i].isPress, original[i].isPress);
        EXPECT_EQ(loaded.inputs()[i].isPlayer2, original[i].isPlayer2);
    }
}
