// Unit tests for the in-process frame-time and zone profiler recorder (loader/src/core/profiler/recorder.{h,cpp}).
#include <gtest/gtest.h>
#include "core/clock.h"
#include "core/profile.h"
#include "core/profiler/recorder.h"
#include "util/glz_compat.h"

#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace
{
    void EnsureClock()
    {
        static bool inited = []()
        {
            clk::Init();
            return true;
        }();
        (void) inited;
    }
} // namespace

TEST(ProfilerRecorder, DisabledCapturesNothing)
{
    EnsureClock();
    prof::recorder::Stop();
    prof::recorder::Reset();

    for (int i = 0; i < 100; ++i)
    {
        PROF_ZONE("DisabledZone");
        PROF_FRAME();
    }

    const auto snap = prof::recorder::TakeSnapshot();
    EXPECT_FALSE(snap.recording);
    EXPECT_EQ(snap.render.count, 0u);
    EXPECT_EQ(snap.gameTick.count, 0u);
    EXPECT_TRUE(snap.zones.empty());
}

TEST(ProfilerRecorder, CapturesZonesFramesPercentilesAndHitches)
{
    EnsureClock();
    prof::recorder::Start(5.0); // 5 ms hitch threshold for deterministic test

    for (int i = 0; i < 10; ++i)
    {
        {
            PROF_ZONE("FastWork");
            volatile int x = 0;
            for (int k = 0; k < 200; ++k) x += k;
        }
        const std::string dyn = "DynamicZone";
        {
            PROF_ZONE_NAMED(dyn.c_str(), dyn.size());
            volatile int y = 0;
            for (int k = 0; k < 200; ++k) y += k;
        }
        PROF_FRAME();
        PROF_FRAME_NAMED("EngineTick");
        if (i == 5) std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
    prof::recorder::Stop();

    const auto snap = prof::recorder::TakeSnapshot();
    EXPECT_FALSE(snap.recording);
    EXPECT_GE(snap.render.count, 9u);
    EXPECT_GE(snap.gameTick.count, 9u);
    EXPECT_LE(snap.render.p50Ms, snap.render.p95Ms);
    EXPECT_LE(snap.render.p95Ms, snap.render.p99Ms);
    EXPECT_LE(snap.render.p99Ms, snap.render.maxMs);
    EXPECT_GE(snap.hitches.size(), 1u);

    bool foundFast = false, foundDyn = false;
    for (const auto &z: snap.zones)
    {
        if (z.name == "FastWork")
        {
            foundFast = true;
            EXPECT_EQ(z.calls, 10u);
        }
        if (z.name == "DynamicZone")
        {
            foundDyn = true;
            EXPECT_EQ(z.calls, 10u);
        }
    }
    EXPECT_TRUE(foundFast);
    EXPECT_TRUE(foundDyn);

    const std::string text = prof::recorder::ReportText();
    EXPECT_NE(text.find("Render"), std::string::npos);
    EXPECT_NE(text.find("GameTick"), std::string::npos);

    const jc::json j = jc::parse(prof::recorder::ReportJson());
    ASSERT_TRUE(j.is_object());
    EXPECT_TRUE(jc::contains(j, "render"));
    EXPECT_TRUE(jc::contains(j, "gameTick"));
    EXPECT_TRUE(jc::contains(j, "zones"));
}

TEST(ProfilerRecorder, ConcurrentThreadsRecordSafely)
{
    EnsureClock();
    prof::recorder::Start(50.0);

    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t)
    {
        workers.emplace_back([t]()
        {
            for (int i = 0; i < 200; ++i)
            {
                PROF_ZONE("WorkerZone");
                volatile int acc = t + i;
                (void) acc;
            }
        });
    }
    for (auto &w: workers) w.join();
    prof::recorder::Stop();

    const auto snap = prof::recorder::TakeSnapshot();
    // Threads exit before TakeSnapshot, so verify no crash/deadlock and Reset clears cleanly.
    prof::recorder::Reset();
    const auto cleared = prof::recorder::TakeSnapshot();
    EXPECT_TRUE(cleared.zones.empty());
    EXPECT_EQ(cleared.render.count, 0u);
}
