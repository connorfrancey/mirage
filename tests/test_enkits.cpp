#include "core/tasks.h"

#include <TaskScheduler.h>
#include <gtest/gtest.h>

#include <atomic>
#include <numeric>
#include <vector>

TEST(EnkiTS, DirectTaskSchedulerParallelSet)
{
    enki::TaskScheduler ts;
    enki::TaskSchedulerConfig cfg;
    cfg.numTaskThreadsToCreate = 2;
    ts.Initialize(cfg);

    constexpr std::uint32_t kCount = 4096;
    std::vector<std::uint32_t> values(kCount, 0);
    enki::TaskSet set(kCount, [&](enki::TaskSetPartition range, std::uint32_t)
    {
        for (std::uint32_t i = range.start; i < range.end; ++i) values[i] = i * 2u;
    });
    ts.AddTaskSetToPipe(&set);
    ts.WaitforTask(&set);

    for (std::uint32_t i = 0; i < kCount; ++i) EXPECT_EQ(values[i], i * 2u);
    ts.WaitforAllAndShutdown();
}

TEST(EnkiTS, TasksParallelForInlineAndThreaded)
{
    constexpr std::uint32_t kCount = 2048;
    std::vector<int> out(kCount, 0);

    // Inline fallback when tasks::Start() has not been called
    tasks::ParallelFor(kCount, 64, [&](std::uint32_t s, std::uint32_t e, std::uint32_t)
    {
        for (std::uint32_t i = s; i < e; ++i) out[i] = static_cast<int>(i + 1);
    });
    for (std::uint32_t i = 0; i < kCount; ++i) EXPECT_EQ(out[i], static_cast<int>(i + 1));

    // Threaded execution via enkiTS when tasks::Start() is active
    tasks::Start(2);
    std::fill(out.begin(), out.end(), 0);
    tasks::ParallelFor(kCount, 64, [&](std::uint32_t s, std::uint32_t e, std::uint32_t)
    {
        for (std::uint32_t i = s; i < e; ++i) out[i] = static_cast<int>(i * 3);
    });
    tasks::Stop();

    for (std::uint32_t i = 0; i < kCount; ++i) EXPECT_EQ(out[i], static_cast<int>(i * 3));
}
