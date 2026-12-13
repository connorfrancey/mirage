// Microbenchmark measuring PROF_ZONE overhead when disabled vs enabled.
#include <benchmark/benchmark.h>
#include "core/clock.h"
#include "core/profile.h"
#include "core/profiler/recorder.h"

namespace
{
    void EnsureClockInit()
    {
        static bool ok = []()
        {
            clk::Init();
            return true;
        }();
        (void) ok;
    }

    void BM_ProfZone_Disabled(benchmark::State &state)
    {
        EnsureClockInit();
        prof::recorder::Stop();
        for (auto _: state)
        {
            PROF_ZONE("BenchDisabled");
            benchmark::DoNotOptimize(0);
        }
    }

    void BM_ProfZone_Enabled(benchmark::State &state)
    {
        EnsureClockInit();
        prof::recorder::Start(100.0);
        for (auto _: state)
        {
            PROF_ZONE("BenchEnabled");
            benchmark::DoNotOptimize(0);
        }
        prof::recorder::Stop();
    }
} // namespace

BENCHMARK(BM_ProfZone_Disabled);
BENCHMARK(BM_ProfZone_Enabled);
