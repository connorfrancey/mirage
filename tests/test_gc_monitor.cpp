// Unit tests for UE3 GC monitor statistics (loader/src/runtime/engine/gc_monitor.h).
#include <gtest/gtest.h>
#include "runtime/engine/gc_monitor.h"

TEST(GcMonitor, TracksCollectAndPurgeTimings)
{
    namespace gc = mirage::gc;
    gc::Reset();

    gc::RecordCollect(12.5, true, 52000, 48000);
    gc::RecordCollect(4.5, false, 48500, 48200);
    gc::RecordPurge(1.2);
    gc::RecordPurge(2.8);

    const auto s = gc::ReadStats();
    EXPECT_EQ(s.collectRuns, 2u);
    EXPECT_EQ(s.fullPurgeRuns, 1u);
    EXPECT_DOUBLE_EQ(s.totalCollectMs, 17.0);
    EXPECT_DOUBLE_EQ(s.maxCollectMs, 12.5);
    EXPECT_DOUBLE_EQ(s.lastCollectMs, 4.5);
    EXPECT_EQ(s.lastObjectsBefore, 48500u);
    EXPECT_EQ(s.lastObjectsAfter, 48200u);
    EXPECT_EQ(s.purgeSlices, 2u);
    EXPECT_DOUBLE_EQ(s.totalPurgeMs, 4.0);
    EXPECT_DOUBLE_EQ(s.maxPurgeMs, 2.8);

    const std::string text = gc::ReportText();
    EXPECT_NE(text.find("UE3 GC"), std::string::npos);

    gc::Reset();
    EXPECT_EQ(gc::ReadStats().collectRuns, 0u);
}
