// The level loading bar's arithmetic (runtime/content/load_progress.h).
#include "runtime/content/load_progress.h"

#include <gtest/gtest.h>

using mirage::load_progress::Ratio;

TEST(LoadProgress, NoRememberedTotalIsZero)
{
    EXPECT_EQ(Ratio(500, 0), 0.f);
}

TEST(LoadProgress, FractionOfTheRememberedTotal)
{
    EXPECT_FLOAT_EQ(Ratio(250, 1000), 0.25f);
    EXPECT_FLOAT_EQ(Ratio(0, 1000), 0.f);
}

TEST(LoadProgress, NeverReachesOneBeforeTheLoadFinishes)
{
    // A map that grew since it was measured (a mod added packages) must not show 100% early
    EXPECT_LT(Ratio(1000, 1000), 1.f);
    EXPECT_LT(Ratio(5000, 1000), 1.f);
    EXPECT_FLOAT_EQ(Ratio(5000, 1000), 0.99f);
}

TEST(LoadProgress, LargeByteCountsDoNotOverflow)
{
    EXPECT_FLOAT_EQ(Ratio(3ull << 30, 6ull << 30), 0.5f);
}
