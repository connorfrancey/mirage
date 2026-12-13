#include "tas/frame_controller.h"

#include <algorithm>
#include <cmath>

namespace tas
{
    void FrameController::Reset()
    {
        mode_ = Mode::Idle;
        armed_ = false;
        paused_ = false;
        seeking_ = false;
        seekTarget_ = 0;
        totalFrames_ = 0;
        frame_ = 0;
        stepBudget_ = 0;
        virtualTime_ = 0.0;
        lastReal_ = 0.0;
        paceAnchorReal_ = 0.0;
        paceAnchorSim_ = 0.0;
    }

    bool FrameController::StartRecording(float fixedHz, float realtimeCap, bool armed, double nowReal)
    {
        mode_ = Mode::Recording;
        fixedHz_ = (std::isfinite(fixedHz) && fixedHz >= 0.f) ? fixedHz : 60.f;
        realtimeCap_ = (std::isfinite(realtimeCap) && realtimeCap >= 0.f) ? realtimeCap : 62.f;
        armed_ = armed;
        paused_ = false;
        seeking_ = false;
        seekTarget_ = 0;
        totalFrames_ = 0;
        frame_ = 0;
        stepBudget_ = 0;
        virtualTime_ = 0.0;
        lastReal_ = nowReal;
        paceAnchorReal_ = nowReal;
        paceAnchorSim_ = 0.0;
        return true;
    }

    bool FrameController::StartPlaying(std::size_t totalFrames, float speed, bool armed, double nowReal)
    {
        mode_ = Mode::Playing;
        totalFrames_ = totalFrames;
        speed_ = (std::isfinite(speed) && speed >= 0.f) ? speed : 1.f;
        armed_ = armed;
        paused_ = false;
        seeking_ = false;
        seekTarget_ = 0;
        frame_ = 0;
        stepBudget_ = 0;
        virtualTime_ = 0.0;
        lastReal_ = nowReal;
        paceAnchorReal_ = nowReal;
        paceAnchorSim_ = 0.0;
        return true;
    }

    bool FrameController::ArmTriggered(double nowReal)
    {
        if (mode_ == Mode::Idle || !armed_) return false;
        armed_ = false;
        lastReal_ = nowReal;
        paceAnchorReal_ = nowReal;
        paceAnchorSim_ = virtualTime_;
        return true;
    }

    bool FrameController::TakeOver(float fixedHz, float realtimeCap, double nowReal)
    {
        if (mode_ != Mode::Playing || armed_) return false;
        mode_ = Mode::Recording;
        fixedHz_ = (std::isfinite(fixedHz) && fixedHz >= 0.f) ? fixedHz : 60.f;
        realtimeCap_ = (std::isfinite(realtimeCap) && realtimeCap >= 0.f) ? realtimeCap : 62.f;
        seeking_ = false;
        stepBudget_ = 0;
        lastReal_ = nowReal;
        paceAnchorReal_ = nowReal;
        paceAnchorSim_ = virtualTime_;
        return true;
    }

    void FrameController::Stop()
    {
        Reset();
    }

    void FrameController::SetPaused(bool paused, double nowReal)
    {
        if (mode_ == Mode::Idle || armed_) return;
        paused_ = paused;
        if (!paused_)
        {
            stepBudget_ = 0;
            lastReal_ = nowReal;
            paceAnchorReal_ = nowReal;
            paceAnchorSim_ = virtualTime_;
        }
    }

    void FrameController::TogglePause(double nowReal)
    {
        SetPaused(!paused_, nowReal);
    }

    bool FrameController::Advance(int frames, double nowReal)
    {
        if (mode_ == Mode::Idle || armed_ || frames <= 0) return false;
        paused_ = true;
        seeking_ = false;
        stepBudget_ += frames;
        lastReal_ = nowReal;
        paceAnchorReal_ = nowReal;
        paceAnchorSim_ = virtualTime_;
        return true;
    }

    void FrameController::SetSpeed(float speed, double nowReal)
    {
        speed_ = (std::isfinite(speed) && speed >= 0.f) ? speed : 1.f;
        paceAnchorReal_ = nowReal;
        paceAnchorSim_ = virtualTime_;
    }

    void FrameController::SetFixedHz(float fixedHz, float realtimeCap)
    {
        fixedHz_ = (std::isfinite(fixedHz) && fixedHz >= 0.f) ? fixedHz : 60.f;
        realtimeCap_ = (std::isfinite(realtimeCap) && realtimeCap >= 0.f) ? realtimeCap : 62.f;
    }

    bool FrameController::BeginSeek(std::size_t targetFrame, double nowReal)
    {
        if (mode_ != Mode::Playing) return false;
        seeking_ = true;
        seekTarget_ = targetFrame;
        paused_ = false;
        stepBudget_ = 0;
        paceAnchorReal_ = nowReal;
        paceAnchorSim_ = virtualTime_;
        return true;
    }

    void FrameController::CancelSeek()
    {
        seeking_ = false;
    }

    void FrameController::SyncPosition(std::size_t frame, double virtualTime, double nowReal)
    {
        frame_ = frame;
        virtualTime_ = std::max(0.0, virtualTime);
        lastReal_ = nowReal;
        paceAnchorReal_ = nowReal;
        paceAnchorSim_ = virtualTime_;
    }

    StepDecision FrameController::Evaluate(double nowReal, double playbackDt)
    {
        StepDecision d;
        d.frameIndex = frame_;
        d.virtualTime = virtualTime_;

        if (mode_ == Mode::Idle || armed_)
        {
            d.action = StepAction::Passthrough;
            return d;
        }

        // Reached seek target -> stop seeking and pause right at targetFrame
        if (seeking_ && frame_ >= seekTarget_)
        {
            seeking_ = false;
            paused_ = true;
            stepBudget_ = 0;
        }

        // Paused with no step budget -> wait
        if (paused_ && stepBudget_ <= 0)
        {
            d.action = StepAction::WaitPaused;
            return d;
        }

        // Compute simulation dt for this frame
        double dt = 1.0 / 60.0;
        if (mode_ == Mode::Playing)
        {
            dt = (std::isfinite(playbackDt) && playbackDt > 0.0) ? playbackDt : (1.0 / 60.0);
        } else // Recording
        {
            if (fixedHz_ > 0.f)
            {
                dt = 1.0 / static_cast<double>(fixedHz_);
            } else
            {
                const double raw = std::clamp(nowReal - lastReal_, 0.0005, 0.25);
                const double minDt = realtimeCap_ > 0.f ? (1.0 / static_cast<double>(realtimeCap_)) : 0.0;
                if (minDt > 0.0 && raw < minDt)
                {
                    d.action = StepAction::WaitPace;
                    d.waitSeconds = minDt - raw;
                    return d;
                }
                dt = raw;
            }
        }

        // Pacing when not seeking and not frame-stepping and speed > 0
        const bool shouldPace = !seeking_ && stepBudget_ <= 0 && speed_ > 0.f &&
                                (mode_ == Mode::Playing || fixedHz_ > 0.f);
        if (shouldPace)
        {
            const double targetReal = paceAnchorReal_ + (virtualTime_ - paceAnchorSim_) / static_cast<double>(speed_);
            if (nowReal + 0.0002 < targetReal)
            {
                d.action = StepAction::WaitPace;
                d.waitSeconds = targetReal - nowReal;
                return d;
            }
        }

        d.action = StepAction::Execute;
        d.dt = dt;
        d.virtualTime = virtualTime_;
        d.frameIndex = frame_;
        return d;
    }

    void FrameController::CommitFrame(double executedDt, double nowReal)
    {
        if (mode_ == Mode::Idle || armed_) return;
        if (!std::isfinite(executedDt) || executedDt <= 0.0) executedDt = 1.0 / 60.0;
        virtualTime_ += executedDt;
        ++frame_;
        lastReal_ = nowReal;
        if (stepBudget_ > 0) --stepBudget_;
    }
} // namespace tas
