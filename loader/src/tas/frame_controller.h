#pragma once
// Deterministic frame-step controller and session state machine for Mirage TAS 2.0.
// Pure C++ with no Windows/UE3 dependencies so every state transition, frame step, pause,
// speed pacing, and seek target can be unit-tested offline.

#include <cstddef>
#include <cstdint>

namespace tas
{
    enum class Mode : std::uint8_t
    {
        Idle = 0,
        Recording = 1,
        Playing = 2,
    };

    enum class StepAction : std::uint8_t
    {
        Passthrough = 0, // Session not driving the clock (Idle or Armed waiting for trigger)
        WaitPaused = 1,  // Session paused: do not advance simulation; yield & poll commands
        WaitPace = 2,    // Waiting for real-time pacing budget before executing next frame
        Execute = 3,     // Execute exactly one simulation frame with `dt` and `virtualTime`
    };

    struct StepDecision
    {
        StepAction action = StepAction::Passthrough;
        double virtualTime = 0.0;
        double dt = 0.0;
        double waitSeconds = 0.0; // Hint for WaitPace
        std::size_t frameIndex = 0;
    };

    class FrameController
    {
    public:
        void Reset();

        // Validated session transitions
        bool StartRecording(float fixedHz, float realtimeCap, bool armed, double nowReal);
        bool StartPlaying(std::size_t totalFrames, float speed, bool armed, double nowReal);
        bool ArmTriggered(double nowReal);
        bool TakeOver(float fixedHz, float realtimeCap, double nowReal);
        void Stop();

        // Playback / recording controls
        void SetPaused(bool paused, double nowReal);
        void TogglePause(double nowReal);
        bool Advance(int frames, double nowReal); // Executes exactly `frames` simulation ticks, then pauses
        void SetSpeed(float speed, double nowReal);
        void SetFixedHz(float fixedHz, float realtimeCap);

        // Seeking: runs as fast as possible up to `targetFrame`, then pauses
        bool BeginSeek(std::size_t targetFrame, double nowReal);
        void CancelSeek();

        // Called on every simulation frame boundary (TimeHook).
        // `playbackDt`: dt of replay.frames[frame] when Mode::Playing (ignored in Recording).
        StepDecision Evaluate(double nowReal, double playbackDt = 0.0);

        // Must be called immediately after executing the simulation frame returned by Evaluate().
        void CommitFrame(double executedDt, double nowReal);

        // Queries
        Mode GetMode() const { return mode_; }
        bool IsActive() const { return mode_ != Mode::Idle; }
        bool IsArmed() const { return armed_; }
        bool IsPaused() const { return paused_; }
        bool IsSeeking() const { return seeking_; }
        std::size_t SeekTarget() const { return seekTarget_; }
        std::size_t CurrentFrame() const { return frame_; }
        double VirtualTime() const { return virtualTime_; }
        float Speed() const { return speed_; }
        float FixedHz() const { return fixedHz_; }
        int PendingSteps() const { return stepBudget_; }

        // Allows the session to update virtualTime/frame after a snapshot restore
        void SyncPosition(std::size_t frame, double virtualTime, double nowReal);

    private:
        Mode mode_ = Mode::Idle;
        bool armed_ = false;
        bool paused_ = false;
        bool seeking_ = false;
        std::size_t seekTarget_ = 0;
        std::size_t totalFrames_ = 0;
        std::size_t frame_ = 0;
        int stepBudget_ = 0;

        float fixedHz_ = 60.f;
        float realtimeCap_ = 62.f;
        float speed_ = 1.f;

        double virtualTime_ = 0.0;
        double lastReal_ = 0.0;
        double paceAnchorReal_ = 0.0;
        double paceAnchorSim_ = 0.0;
    };
} // namespace tas
