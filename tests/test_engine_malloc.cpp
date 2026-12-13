// Unit tests for GMalloc read-only instrumentation (loader/src/runtime/mem/engine_malloc.{h,cpp}).
#include <gtest/gtest.h>
#include "runtime/mem/engine_malloc.h"

TEST(EngineMalloc, RecordsSizeClassesLargeAllocsAndTimings)
{
    namespace em = mirage::mem::engine_malloc;
    em::Reset();
    em::SetLargeThreshold(1u << 20); // 1 MB

    em::RecordMalloc(32, 120.0);
    em::RecordMalloc(512, 240.0);
    em::RecordMalloc(2u << 20, 4000.0);
    em::RecordRealloc(1024, 300.0);
    em::RecordFree(90.0);

    const auto s = em::ReadStats();
    EXPECT_EQ(s.mallocCalls, 3u);
    EXPECT_EQ(s.reallocCalls, 1u);
    EXPECT_EQ(s.freeCalls, 1u);
    EXPECT_EQ(s.bytesRequested, 32u + 512u + (2u << 20));
    EXPECT_EQ(s.reallocBytesRequested, 1024u);
    EXPECT_EQ(s.largeAllocations, 1u);
    EXPECT_EQ(s.maxSingleAllocation, 2u << 20);
    EXPECT_EQ(s.mallocTiming.samples, 4u);
    EXPECT_EQ(s.freeTiming.samples, 1u);
    EXPECT_GT(s.mallocTiming.averageNs, 0.0);

    const std::string report = em::ReportText();
    EXPECT_NE(report.find("GMalloc"), std::string::npos);

    em::Reset();
    const auto cleared = em::ReadStats();
    EXPECT_EQ(cleared.mallocCalls, 0u);
    EXPECT_EQ(cleared.bytesRequested, 0u);
}
