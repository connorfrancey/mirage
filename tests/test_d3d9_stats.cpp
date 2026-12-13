// Unit tests for D3D9 draw-call and redundant-state telemetry (loader/src/render/d3d9_stats.{h,cpp}).
#include <gtest/gtest.h>
#include "render/d3d9_stats.h"

TEST(D3D9Stats, TracksDrawsRedundantStatesAndRollingGpuStats)
{
    namespace ds = render::d3d9_stats;
    ds::Reset();

    // Frame 1: 2 draws, 3 RS calls (1 redundant), 3 tex binds (1 redundant), 3 shader switches (1 redundant)
    ds::RecordDraw(120);
    ds::RecordDraw(280);
    ds::RecordRenderState(7, 1);  // ZENABLE = 1
    ds::RecordRenderState(7, 1);  // redundant
    ds::RecordRenderState(7, 0);  // changed
    const int texA = 1, texB = 2;
    ds::RecordTexture(0, &texA);
    ds::RecordTexture(0, &texA);  // redundant
    ds::RecordTexture(0, &texB);
    const int vsA = 1, psA = 2;
    ds::RecordShader(false, &vsA);
    ds::RecordShader(false, &vsA); // redundant
    ds::RecordShader(true, &psA);
    ds::FinishFrame(4.0);

    // Frame 2: 1 draw, GPU 8.0 ms
    ds::RecordDraw(500);
    ds::FinishFrame(8.0);

    const auto s = ds::ReadSnapshot();
    EXPECT_EQ(s.frames, 2u);
    EXPECT_DOUBLE_EQ(s.avgDrawCalls, 1.5);
    EXPECT_DOUBLE_EQ(s.maxDrawCalls, 2.0);
    EXPECT_DOUBLE_EQ(s.avgPrimitives, 450.0);
    EXPECT_NEAR(s.avgGpuMs, 6.0, 0.01);
    EXPECT_DOUBLE_EQ(s.maxGpuMs, 8.0);
    EXPECT_NEAR(s.redundantRenderStatePct, 33.33, 0.1);
    EXPECT_NEAR(s.redundantTexturePct, 33.33, 0.1);
    EXPECT_NEAR(s.redundantShaderPct, 33.33, 0.1);

    const std::string text = ds::ReportText();
    EXPECT_NE(text.find("D3D9"), std::string::npos);

    ds::Reset();
    EXPECT_EQ(ds::ReadSnapshot().frames, 0u);
}
