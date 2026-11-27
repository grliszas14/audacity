/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  PlaybackStretchers.h

  Changes the speed of a stream of audio, e.g. of the mix that is played back.

**********************************************************************/
#pragma once

#include <cstddef>
#include <memory>
#include <vector>

class Resample;

namespace staffpad {
class TimeAndPitch;
}

//! Takes audio in and gives it out at another speed. Knows nothing of where the audio comes from or goes to.
class TIME_AND_PITCH_API IStretcher
{
public:
    using Channels = std::vector<std::vector<float> >;

    virtual ~IStretcher();

    //! Twice as fast at 2, half as fast at 0.5. Can change between calls of Process.
    virtual void SetSpeed(double speed) = 0;

    //! Takes `frames` of every channel of the input, and appends to the output what is ready by then.
    //! That can be less than what the input makes at this speed, or nothing: the rest comes with later calls.
    virtual void Process(const float* const* input, size_t frames, Channels& output) = 0;

    //! How many frames after the output of the input that made it a sound comes out, at this speed
    virtual size_t OutputLatencyFrames(double speed) const = 0;

    //! How many frames will be made of what was taken in but waits for more to be processed
    virtual double PendingOutputFrames() const = 0;
};

//! Changes the speed by resampling, so that the pitch changes with it, like a tape played faster or slower
class TIME_AND_PITCH_API PitchShiftingStretcher final : public IStretcher
{
public:
    explicit PitchShiftingStretcher(size_t numChannels);
    ~PitchShiftingStretcher() override;

    void SetSpeed(double speed) override;
    void Process(const float* const* input, size_t frames, Channels& output) override;
    size_t OutputLatencyFrames(double speed) const override;
    double PendingOutputFrames() const override;

private:
    std::vector<std::unique_ptr<Resample> > mResamplers;
    double mSpeed = 1.0;
};

//! Changes the speed by time stretching, so that the pitch stays as it is
class TIME_AND_PITCH_API PitchPreservingStretcher final : public IStretcher
{
public:
    PitchPreservingStretcher(double sampleRate, size_t numChannels);
    ~PitchPreservingStretcher() override;

    //! The frames the stretching looks at at once
    static size_t WindowFrames(double sampleRate);
    static size_t OutputLatencyFrames(double sampleRate, double speed);

    void SetSpeed(double speed) override;
    void Process(const float* const* input, size_t frames, Channels& output) override;
    size_t OutputLatencyFrames(double speed) const override;
    double PendingOutputFrames() const override;

private:
    //! The time stretching takes one or two channels at a time
    struct Group {
        std::unique_ptr<staffpad::TimeAndPitch> timeAndPitch;
        size_t firstChannel = 0;
        size_t numChannels = 0;
    };

    std::vector<Group> mGroups;
    std::vector<std::vector<float> > mScratch;
    double mSampleRate = 44100.0;
    double mSpeed = 0.0;
};
