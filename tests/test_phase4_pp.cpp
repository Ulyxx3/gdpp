#include "TestFramework.hpp"

#include "core/PPEngine.hpp"
#include "core/SessionManager.hpp"

#include <cmath>

using namespace gdpp::core;

namespace {

    LevelDifficultyProfile makeTestProfile() {
        LevelDifficultyProfile p;
        p.levelId = 420;
        p.levelVersion = 1;
        p.starRating = 7.5f;
        p.maxPP = 500.f;
        p.levelLengthX = 1000.f;

        // 10 sections of 100 units each:
        // Sections 0..3 easy (10 PP each), Section 4 HARD CHOKE (260 PP), Sections 5..9 medium/easy (40 PP each) -> sum = 500 PP
        const float weights[10] = {10.f, 10.f, 10.f, 10.f, 260.f, 40.f, 40.f, 40.f, 40.f, 40.f};
        for (uint32_t i = 0; i < 10; ++i) {
            p.curve.push_back(StrainBucket{
                .progressPct = (static_cast<float>(i) + 0.5f) * 10.f,
                .startX = static_cast<float>(i) * 100.f,
                .endX = static_cast<float>(i + 1) * 100.f,
                .strain = (i == 4) ? 20.f : 2.f,
                .peakCps = (i == 4) ? 10.f : 3.f,
                .minWindowTicks = static_cast<uint16_t>((i == 4) ? 1 : 20),
                .isChokePoint = (i == 4),
                .isSpamSection = false,
                .ppWeight = weights[i]
            });
        }

        p.chokePoints.push_back(ChokePoint{
            .id = 1,
            .startX = 400.f,
            .endX = 500.f,
            .peakX = 450.f,
            .progressPct = 45.f,
            .peakStrain = 20.f,
            .minWindowTicks = 1,
            .ppWeight = 260.f
        });
        return p;
    }

    void advanceClean(SessionManager& mgr, float startX, float endX, float stepX, uint32_t& tick) {
        for (float x = startX; x <= endX; x += stepX) {
            tick += 2u;
            float pct = (x / 1000.f) * 100.f;
            mgr.onPhysicsTick(x, pct, tick * 2u);
        }
    }

} // namespace

GDPP_TEST(CleanFullRunEarnsFullMaxPPAndAllChokes) {
    SessionManager mgr;
    auto profile = makeTestProfile();
    mgr.beginSession(420, 1, profile);

    uint32_t tick = 0;
    advanceClean(mgr, 0.f, 1000.f, 5.f, tick);
    auto finalState = mgr.completeRun();

    EXPECT_NEAR(finalState.currentPP, 500.f, 0.1f);
    EXPECT_EQ(finalState.totalNoclipMisses, 0u);
    EXPECT_NEAR(finalState.effectiveMisses, 0.f, 1e-4);
    EXPECT_EQ(finalState.cleanChokes, 1u);
    EXPECT_EQ(finalState.totalChokes, 1u);
    EXPECT_EQ(finalState.cleanSections, 10u);
    EXPECT_EQ(finalState.failedSections, 0u);

    auto events = mgr.drainEvents();
    bool sawChokeClear = false;
    for (auto const& ev : events) {
        if (ev.type == PPEventType::CleanChokePassed) {
            sawChokeClear = true;
            EXPECT_NEAR(ev.deltaPP, 260.f, 0.1f);
        }
    }
    EXPECT_TRUE(sawChokeClear);
}

GDPP_TEST(HardChokePointAwardsFarMorePPThanEasySection) {
    SessionManager mgr;
    mgr.beginSession(420, 1, makeTestProfile());

    uint32_t tick = 0;
    // Pass easy section 0 cleanly (10 PP)
    advanceClean(mgr, 0.f, 105.f, 5.f, tick);
    float ppAfterEasy = mgr.state().currentPP;
    EXPECT_NEAR(ppAfterEasy, 10.f, 0.1f);

    // Pass easy sections 1..3 cleanly (+30 PP -> 40 PP)
    advanceClean(mgr, 110.f, 400.f, 5.f, tick);
    float ppBeforeChoke = mgr.state().currentPP;
    EXPECT_NEAR(ppBeforeChoke, 40.f, 0.1f);

    // Pass HARD choke section 4 cleanly (+260 PP -> 300 PP)
    advanceClean(mgr, 405.f, 505.f, 5.f, tick);
    float ppAfterChoke = mgr.state().currentPP;
    EXPECT_NEAR(ppAfterChoke, 300.f, 0.1f);
    EXPECT_TRUE((ppAfterChoke - ppBeforeChoke) > (ppAfterEasy * 10.f));
}

GDPP_TEST(LateMissVisiblyDecreasesTotalPP) {
    SessionManager mgr;
    mgr.beginSession(420, 1, makeTestProfile());

    uint32_t tick = 0;
    // Clean up through the hard choke point (300 PP earned)
    advanceClean(mgr, 0.f, 550.f, 5.f, tick);
    float ppBeforeLateMiss = mgr.state().currentPP;
    EXPECT_NEAR(ppBeforeLateMiss, 300.f, 0.1f);

    // Drain earlier events before triggering late miss
    (void) mgr.drainEvents();

    // Noclip a spike at x = 620 (outside choke point -> missWeight = 1.0, decay = 0.94)
    tick += 2u;
    mgr.onNoclipCollision(620.f, tick * 2u, 8, static_cast<uintptr_t>(0xBEEF));
    mgr.onPhysicsTick(620.f, 62.f, tick * 2u);

    float ppAfterLateMiss = mgr.state().currentPP;
    EXPECT_TRUE(ppAfterLateMiss < ppBeforeLateMiss);
    EXPECT_NEAR(ppAfterLateMiss, 300.f * 0.94f, 0.2f);
    EXPECT_EQ(mgr.state().totalNoclipMisses, 1u);

    auto events = mgr.drainEvents();
    bool sawNegativeDelta = false;
    for (auto const& ev : events) {
        if (ev.type == PPEventType::MissPenaltyApplied && ev.deltaPP < 0.f) {
            sawNegativeDelta = true;
        }
    }
    EXPECT_TRUE(sawNegativeDelta);
}

GDPP_TEST(AntiCheeseContinuousWallFailsAllCoveredBuckets) {
    SessionManager mgr;
    mgr.beginSession(420, 1, makeTestProfile());

    uint32_t tick = 0;
    // Pass sections 0 & 1 cleanly (20 PP)
    advanceClean(mgr, 0.f, 200.f, 5.f, tick);

    // Continuously drag inside the same solid wall (obstacleKey = 0x1234) across sections 2, 3, and 4 (x = 210..490)
    const uintptr_t wallPtr = 0x1234u;
    for (float x = 210.f; x <= 490.f; x += 5.f) {
        tick += 2u;
        mgr.onNoclipCollision(x, tick * 2u, 1, wallPtr);
        mgr.onPhysicsTick(x, (x / 1000.f) * 100.f, tick * 2u);
    }

    // All 3 covered sections (2, 3, 4) MUST be Failed with 0 PP awarded!
    EXPECT_EQ(mgr.state().sections[2].status, SectionStatus::Failed);
    EXPECT_EQ(mgr.state().sections[3].status, SectionStatus::Failed);
    EXPECT_EQ(mgr.state().sections[4].status, SectionStatus::Failed);
    EXPECT_EQ(mgr.state().cleanChokes, 0u);
    EXPECT_NEAR(mgr.state().earnedBasePP, 20.f, 0.1f);

    // Miss counting MUST remain deduplicated for the single wall object (NOT 57 ticks!)
    EXPECT_EQ(mgr.state().totalNoclipMisses, 1u);
}

GDPP_TEST(SingleSpikeMultiTickCountsAsOneMiss) {
    SessionManager mgr;
    mgr.beginSession(420, 1, makeTestProfile());

    uint32_t tick = 0;
    advanceClean(mgr, 0.f, 120.f, 5.f, tick);

    const uintptr_t spikePtr = 0x1000u;
    for (int i = 0; i < 10; ++i) {
        tick += 1u;
        mgr.onNoclipCollision(130.f + static_cast<float>(i), tick * 2u, 8, spikePtr);
        mgr.onPhysicsTick(130.f + static_cast<float>(i), 14.f, tick * 2u);
    }

    EXPECT_EQ(mgr.state().totalNoclipMisses, 1u);
    EXPECT_NEAR(mgr.state().effectiveMisses, 1.0f, 1e-4);
    EXPECT_EQ(mgr.state().deadTicks, 10u);
}

GDPP_TEST(ResetAttemptClearsPPEngineState) {
    SessionManager mgr;
    mgr.beginSession(420, 1, makeTestProfile());

    uint32_t tick = 0;
    advanceClean(mgr, 0.f, 520.f, 5.f, tick);
    tick += 2u;
    mgr.onNoclipCollision(530.f, tick * 2u, 8, static_cast<uintptr_t>(0xCAFE));
    mgr.onPhysicsTick(530.f, 53.f, tick * 2u);

    EXPECT_TRUE(mgr.state().currentPP > 0.f);
    EXPECT_EQ(mgr.state().totalNoclipMisses, 1u);
    EXPECT_EQ(mgr.state().cleanChokes, 1u);

    mgr.resetAttempt(RunIntegrityStatus{});
    EXPECT_NEAR(mgr.state().currentPP, 0.f, 1e-4);
    EXPECT_NEAR(mgr.state().earnedBasePP, 0.f, 1e-4);
    EXPECT_NEAR(mgr.state().effectiveMisses, 0.f, 1e-4);
    EXPECT_EQ(mgr.state().totalNoclipMisses, 0u);
    EXPECT_EQ(mgr.state().cleanChokes, 0u);
    EXPECT_EQ(mgr.state().cleanSections, 0u);
    EXPECT_EQ(mgr.state().failedSections, 0u);
    EXPECT_EQ(mgr.state().chokeHudStatus, ChokeHudStatus::Clean);
    EXPECT_EQ(mgr.state().sections[0].status, SectionStatus::Pending);
    EXPECT_EQ(mgr.state().sections[4].status, SectionStatus::Pending);
}
