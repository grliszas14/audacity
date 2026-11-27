/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  PlaybackSpeedStage.cpp

**********************************************************************/
#include "PlaybackSpeedStage.h"

#include <algorithm>
#include <cmath>

double PlaybackSpeedStage::ClampedSpeed(double speed)
{
    if (!(speed > 0.0)) {
        return 1.0;
    }
    return std::clamp(speed, MinSpeed, MaxSpeed);
}

size_t PlaybackSpeedStage::MaxLatencyFrames(double sampleRate)
{
    return PitchPreservingStretcher::OutputLatencyFrames(sampleRate, MinSpeed);
}

void PlaybackSpeedStage::Init(double sampleRate, size_t numChannels, bool enabled)
{
    mSampleRate = sampleRate;
    mNumChannels = numChannels;
    mEnabled = enabled && numChannels > 0;

    mQueue.assign(numChannels, {});
    for (std::vector<float>& channel : mQueue) {
        channel.reserve(static_cast<size_t>(sampleRate));
    }

    mResetRequested.store(false, std::memory_order_relaxed);
    ClearState();
}

void PlaybackSpeedStage::SetPreservePitch(bool preserve)
{
    mPreservePitch.store(preserve, std::memory_order_relaxed);
}

void PlaybackSpeedStage::RequestReset()
{
    mResetRequested.store(true, std::memory_order_relaxed);
}

void PlaybackSpeedStage::ClearState()
{
    for (std::vector<float>& channel : mQueue) {
        channel.clear();
    }
    mDue = 0;
    mInputCarry = 0.0;
    mSpeed = 1.0;
    mStretcher.reset();
    mLatencyFrames.store(0, std::memory_order_relaxed);
    if (mEnabled) {
        MakeStretcher();
    }
}

void PlaybackSpeedStage::MakeStretcher()
{
    mStretcherPreservesPitch = mPreservePitch.load(std::memory_order_relaxed);
    if (mStretcherPreservesPitch) {
        mStretcher = std::make_unique<PitchPreservingStretcher>(mSampleRate, mNumChannels);
    } else {
        mStretcher = std::make_unique<PitchShiftingStretcher>(mNumChannels);
    }
}

size_t PlaybackSpeedStage::QueueFrames() const
{
    return mQueue.empty() ? 0 : mQueue.front().size();
}

bool PlaybackSpeedStage::Bypassed() const
{
    return !mEnabled;
}

size_t PlaybackSpeedStage::InputFramesFor(size_t outputFrames, double speed)
{
    if (!mEnabled) {
        return outputFrames;
    }

    if (mResetRequested.exchange(false, std::memory_order_relaxed)) {
        ClearState();
    }

    mDue += outputFrames;

    if (speed == 1.0) {
        mInputCarry = 0.0;
        return outputFrames;
    }
    const double exact = outputFrames * speed + mInputCarry;
    const double whole = std::floor(exact);
    mInputCarry = exact - whole;
    return static_cast<size_t>(whole);
}

void PlaybackSpeedStage::Push(const float* const* input, size_t frames, double speed)
{
    if (!mEnabled) {
        return;
    }

    //! NOTE Another way of stretching starts from nothing: what the one before held is not played
    if (!mStretcher || mStretcherPreservesPitch != mPreservePitch.load(std::memory_order_relaxed)) {
        MakeStretcher();
    }

    mSpeed = speed;
    mStretcher->SetSpeed(speed);
    if (frames > 0) {
        mStretcher->Process(input, frames, mQueue);
    }
}

size_t PlaybackSpeedStage::TakeUncounted(size_t limit)
{
    if (!mEnabled || !mStretcher) {
        return 0;
    }

    const size_t queued = QueueFrames();
    const size_t uncounted = std::min(limit, queued > mDue ? queued - mDue : 0);
    mDue += uncounted;

    //! NOTE A stretcher gives its frames in blocks: frames that were counted and are not made yet are of what
    //! it took in and has not processed, and do not make the sound later
    const double missing = static_cast<double>(mDue) - static_cast<double>(queued);
    const double latency = mStretcher->OutputLatencyFrames(mSpeed) + mStretcher->PendingOutputFrames() - missing;
    mLatencyFrames.store(static_cast<size_t>(std::max(0.0, latency)), std::memory_order_relaxed);

    return uncounted;
}

size_t PlaybackSpeedStage::Available() const
{
    return std::min(QueueFrames(), mDue);
}

const float* PlaybackSpeedStage::Data(size_t channel) const
{
    return mQueue[channel].data();
}

void PlaybackSpeedStage::Pop(size_t frames)
{
    for (std::vector<float>& channel : mQueue) {
        channel.erase(channel.begin(), channel.begin() + std::min(frames, channel.size()));
    }
    mDue -= std::min(frames, mDue);
}

size_t PlaybackSpeedStage::LatencyFrames() const
{
    return mLatencyFrames.load(std::memory_order_relaxed);
}

void PlaybackSpeedStage::ConformForMeter(const float* input, size_t inputFrames, std::vector<float>& output, size_t outputFrames)
{
    output.assign(outputFrames, 0.0f);
    if (inputFrames == 0 || outputFrames == 0) {
        return;
    }

    for (size_t i = 0; i < outputFrames; ++i) {
        const size_t from = i * inputFrames / outputFrames;
        const size_t to = std::max(from + 1, (i + 1) * inputFrames / outputFrames);
        float peak = input[from];
        for (size_t k = from + 1; k < to && k < inputFrames; ++k) {
            if (std::abs(input[k]) > std::abs(peak)) {
                peak = input[k];
            }
        }
        output[i] = peak;
    }
}
