// The level loading bar's model (runtime/content/load_progress.h): a remembered load as a curve of bytes opened over time.
#include "runtime/content/load_progress.h"

#include <gtest/gtest.h>

using namespace mirage::load_progress;

namespace
{
    // A load that opens 1000 bytes in 10 s: slow for the first 6 s (200 bytes), then fast (800 bytes in 4 s)
    Curve Remembered()
    {
        Curve c;
        c.points = {{0, 0.0}, {200, 6.0}, {1000, 10.0}};
        c.seconds = 10.0;
        c.units = 1000;
        return c;
    }
}

TEST(LoadProgress, AnEmptyCurveIsNotValid)
{
    EXPECT_FALSE(Curve{}.Valid());
    EXPECT_FALSE(EstimateLoad(Curve{}, 100, 3.0).known);
}

TEST(LoadProgress, EquivalentTimeFollowsTheCurve)
{
    const Curve c = Remembered();
    EXPECT_DOUBLE_EQ(EquivalentTime(c, 0), 0.0);
    EXPECT_DOUBLE_EQ(EquivalentTime(c, 100), 3.0);   // Halfway through the slow part
    EXPECT_DOUBLE_EQ(EquivalentTime(c, 200), 6.0);
    EXPECT_DOUBLE_EQ(EquivalentTime(c, 600), 8.0);   // Halfway through the fast part
    EXPECT_DOUBLE_EQ(EquivalentTime(c, 5000), 10.0); // More than last time: at the end, not past it
}

TEST(LoadProgress, ProgressIsPlacedByTimeNotByBytes)
{
    // 200 of 1000 bytes is 20% of the bytes but 60% of the time it took last time
    const Estimate e = EstimateLoad(Remembered(), 200, 6.0);
    ASSERT_TRUE(e.known);
    EXPECT_NEAR(e.progress, 0.6f, 1e-5);
}

TEST(LoadProgress, EtaIsWhatRemainedAtThatPoint)
{
    // Same pace as last time: 6 s in, 4 s left
    const Estimate same = EstimateLoad(Remembered(), 200, 6.0);
    EXPECT_NEAR(same.eta, 4.0, 1e-9);
    // Twice as slow (12 s to reach what took 6 s): twice the time left
    const Estimate slow = EstimateLoad(Remembered(), 200, 12.0);
    EXPECT_NEAR(slow.eta, 8.0, 1e-9);
    // Twice as fast
    const Estimate fast = EstimateLoad(Remembered(), 200, 3.0);
    EXPECT_NEAR(fast.eta, 2.0, 1e-9);
}

TEST(LoadProgress, NoEtaTooEarly)
{
    const Estimate e = EstimateLoad(Remembered(), 20, 0.2);
    EXPECT_TRUE(e.known);
    EXPECT_LT(e.eta, 0.0);
}

TEST(LoadProgress, NeverReachesOneBeforeTheLoadFinishes)
{
    const Estimate e = EstimateLoad(Remembered(), 9999, 30.0);
    EXPECT_LT(e.progress, 1.f);
    EXPECT_FLOAT_EQ(e.progress, 0.99f);
    EXPECT_GE(e.eta, 0.0);
}

TEST(LoadProgress, PaceIsLimitedSoOneStallDoesNotExplodeTheEta)
{
    const Estimate e = EstimateLoad(Remembered(), 200, 600.0); // Ten minutes for what took 6 s
    EXPECT_LE(e.eta, 4.0 * 4.0 + 1e-9);
}
