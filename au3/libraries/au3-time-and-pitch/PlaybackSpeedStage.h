/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  PlaybackSpeedStage.h

**********************************************************************/
#pragma once

#include "PlaybackStretchers.h"

#include <atomic>
#include <cstddef>
#include <memory>
#include <vector>

//! The last stage of playback: plays what was mixed at another speed.
/*!
 What plays back is counted in frames that go to the device. To give that many at a speed other than 1, more or
 fewer frames have to be mixed: InputFramesFor tells how many, and it is always what was counted times the speed,
 so that the mix is never ahead of or behind what was counted. Those frames are then pushed here, and what the
 stretcher makes of them waits to be taken.

 The stretcher is in the way of all that plays, at speed 1 too, where it gives out what it takes in. So the speed
 can change at any time without the stretcher having to start, and what plays is one stream to it, around a loop
 as well.

 A stretcher gives a sound out later than it takes it in: LatencyFrames tells by how much. Nothing here makes up
 for that. Who shows where playback is, or how loud a track is, has to show it that much later.

 Except for SetPreservePitch, RequestReset and LatencyFrames, all is called from the one thread that fills the
 playback buffers, in this order for every pass: InputFramesFor for each slice, Push once, TakeUncounted.
 */
class TIME_AND_PITCH_API PlaybackSpeedStage final
{
public:
    static constexpr double MinSpeed = 0.01;
    static constexpr double MaxSpeed = 3.0;

    static double ClampedSpeed(double speed);

    //! The most that LatencyFrames can be at this sample rate
    static size_t MaxLatencyFrames(double sampleRate);

    //! Before a stream starts. When not enabled, the stage is bypassed for the whole stream.
    void Init(double sampleRate, size_t numChannels, bool enabled);

    //! Whether the pitch stays as it is at speeds other than 1. From any thread.
    void SetPreservePitch(bool preserve);

    //! Forgets all that was taken in, e.g. when playback jumps elsewhere. From any thread.
    void RequestReset();

    //! Whether the mix goes to the device as it is
    bool Bypassed() const;

    //! Counts this many frames to play back, and tells how many to mix for them. Keeps the fractions.
    size_t InputFramesFor(size_t outputFrames, double speed);

    //! What was mixed in a pass
    void Push(const float* const* input, size_t frames, double speed);

    //! Frames the stretcher made that were not counted: it makes more when the speed goes down while it holds
    //! frames taken in at the speed before. They are counted from here on, and the caller has to count them too,
    //! as frames during which the place of playback stands still. No more than the limit at once.
    size_t TakeUncounted(size_t limit);

    //! What waits to be taken, per channel: no more than was counted
    size_t Available() const;
    const float* Data(size_t channel) const;
    void Pop(size_t frames);

    //! How many frames after it was counted a sound plays. From any thread.
    size_t LatencyFrames() const;

    //! Makes inputFrames into outputFrames for a meter: keeps the peaks, not the waveform
    static void ConformForMeter(const float* input, size_t inputFrames, std::vector<float>& output, size_t outputFrames);

private:
    void ClearState();
    void MakeStretcher();
    size_t QueueFrames() const;

    double mSampleRate = 44100.0;
    size_t mNumChannels = 0;
    bool mEnabled = false;

    std::atomic<bool> mPreservePitch { false };
    std::atomic<bool> mResetRequested { false };
    std::atomic<size_t> mLatencyFrames { 0 };

    std::unique_ptr<IStretcher> mStretcher;
    bool mStretcherPreservesPitch = false;

    //! What was rendered and waits to be taken
    IStretcher::Channels mQueue;
    //! How many frames were counted and not taken yet
    size_t mDue = 0;
    double mInputCarry = 0.0;
    double mSpeed = 1.0;
};
