#include "tas/frame_controller.h"

#include <gtest/gtest.h>

TEST(TasFrameController, IdleAndArmedPassthrough)
{
    tas::FrameController fc;
    EXPECT_EQ(fc.GetMode(), tas::Mode::Idle);
    EXPECT_EQ(fc.Evaluate(1.0).action, tas::StepAction::Passthrough);

    ASSERT_TRUE(fc.StartRecording(60.f, 62.f, true, 10.0));
    EXPECT_TRUE(fc.IsArmed());
    EXPECT_EQ(fc.Evaluate(10.5).action, tas::StepAction::Passthrough);

    ASSERT_TRUE(fc.ArmTriggered(11.0));
    EXPECT_FALSE(fc.IsArmed());
    const auto d = fc.Evaluate(11.0);
    EXPECT_EQ(d.action, tas::StepAction::Execute);
    EXPECT_NEAR(d.dt, 1.0 / 60.0, 1e-6);
    EXPECT_EQ(d.frameIndex, 0u);
    fc.CommitFrame(d.dt, 11.0);
    EXPECT_EQ(fc.CurrentFrame(), 1u);
    EXPECT_NEAR(fc.VirtualTime(), 1.0 / 60.0, 1e-6);
}

TEST(TasFrameController, PauseAndExactFrameStepping)
{
    tas::FrameController fc;
    ASSERT_TRUE(fc.StartPlaying(100, 1.f, false, 0.0));
    fc.SetPaused(true, 0.0);
    EXPECT_TRUE(fc.IsPaused());
    EXPECT_EQ(fc.Evaluate(0.5, 1.0 / 60.0).action, tas::StepAction::WaitPaused);

    // Advance exactly 3 frames
    ASSERT_TRUE(fc.Advance(3, 0.5));
    EXPECT_EQ(fc.PendingSteps(), 3);
    for (int i = 0; i < 3; ++i)
    {
        const auto d = fc.Evaluate(0.5, 1.0 / 60.0);
        ASSERT_EQ(d.action, tas::StepAction::Execute);
        EXPECT_EQ(d.frameIndex, static_cast<std::size_t>(i));
        fc.CommitFrame(d.dt, 0.5);
    }
    EXPECT_EQ(fc.CurrentFrame(), 3u);
    EXPECT_EQ(fc.PendingSteps(), 0);
    EXPECT_TRUE(fc.IsPaused());
    EXPECT_EQ(fc.Evaluate(1.0, 1.0 / 60.0).action, tas::StepAction::WaitPaused);
}

TEST(TasFrameController, SpeedPacingAndMaxSpeedSeek)
{
    tas::FrameController fc;
    ASSERT_TRUE(fc.StartPlaying(100, 1.f, false, 100.0));

    // Frame 0 executes immediately at t=100.0
    const auto f0 = fc.Evaluate(100.0, 0.05);
    ASSERT_EQ(f0.action, tas::StepAction::Execute);
    fc.CommitFrame(f0.dt, 100.0);

    // At t=100.01 (only 10ms elapsed, need 50ms at 1x), should pace
    const auto wait1 = fc.Evaluate(100.01, 0.05);
    EXPECT_EQ(wait1.action, tas::StepAction::WaitPace);
    EXPECT_NEAR(wait1.waitSeconds, 0.04, 1e-4);

    // Seeking overrides pacing and runs at max speed until targetFrame, then pauses
    ASSERT_TRUE(fc.BeginSeek(4, 100.01));
    EXPECT_TRUE(fc.IsSeeking());
    for (std::size_t expected = 1; expected < 4; ++expected)
    {
        const auto d = fc.Evaluate(100.01, 0.05);
        ASSERT_EQ(d.action, tas::StepAction::Execute);
        EXPECT_EQ(d.frameIndex, expected);
        fc.CommitFrame(d.dt, 100.01);
    }
    // Now at frame 4 -> seek finishes and pauses
    const auto afterSeek = fc.Evaluate(100.01, 0.05);
    EXPECT_EQ(afterSeek.action, tas::StepAction::WaitPaused);
    EXPECT_FALSE(fc.IsSeeking());
    EXPECT_TRUE(fc.IsPaused());
    EXPECT_EQ(fc.CurrentFrame(), 4u);
}

TEST(TasFrameController, TakeOverTransitionsPlayingToRecording)
{
    tas::FrameController fc;
    EXPECT_FALSE(fc.TakeOver(60.f, 62.f, 0.0)); // Invalid while Idle

    ASSERT_TRUE(fc.StartPlaying(50, 1.f, false, 0.0));
    fc.SyncPosition(10, 10.0 / 60.0, 1.0);
    ASSERT_TRUE(fc.TakeOver(120.f, 0.f, 1.0));
    EXPECT_EQ(fc.GetMode(), tas::Mode::Recording);
    EXPECT_EQ(fc.CurrentFrame(), 10u);

    const auto d = fc.Evaluate(1.0);
    ASSERT_EQ(d.action, tas::StepAction::Execute);
    EXPECT_NEAR(d.dt, 1.0 / 120.0, 1e-6);
}
