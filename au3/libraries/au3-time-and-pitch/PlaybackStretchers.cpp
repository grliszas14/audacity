/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  PlaybackStretchers.cpp

**********************************************************************/
#include "PlaybackStretchers.h"

#include "StaffPad/TimeAndPitch.h"

#include "au3-math/Resample.h"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace {
//! The speeds the resamplers are made for: they need to know the range of their factors beforehand
constexpr double minSpeed = 0.01;
constexpr double maxSpeed = 32.0;

constexpr int maxBlockSize = 1024;

//! What staffpad::TimeAndPitch gives is softer than what it takes by this much, at any speed: where it evens out its
//! overlapping windows, it divides by 1 + 1/16 instead of 1, so as to fade in from nothing without a click.
constexpr float stretcherGain = 16.0f / 17.0f;

//! As for the stretching of clips: a window of about 93 ms, whatever the sample rate
int FftSize(double sampleRate)
{
    return 1 << (12 + static_cast<int>(std::round(std::log2(sampleRate / 44100.0))));
}
}

IStretcher::~IStretcher() = default;

PitchShiftingStretcher::PitchShiftingStretcher(size_t numChannels)
{
    mResamplers.reserve(numChannels);
    for (size_t i = 0; i < numChannels; ++i) {
        mResamplers.push_back(std::make_unique<Resample>(false, 1.0 / maxSpeed, 1.0 / minSpeed));
    }
}

PitchShiftingStretcher::~PitchShiftingStretcher() = default;

void PitchShiftingStretcher::SetSpeed(double speed)
{
    mSpeed = std::clamp(speed, minSpeed, maxSpeed);
}

void PitchShiftingStretcher::Process(const float* const* input, size_t frames, Channels& output)
{
    assert(output.size() == mResamplers.size());
    if (frames == 0 || output.size() != mResamplers.size()) {
        return;
    }

    const double factor = 1.0 / mSpeed;
    const size_t capacity = static_cast<size_t>(std::ceil(frames * factor)) + 16;
    const size_t start = output.front().size();

    //! NOTE The channels are given the same input and factor, so they give the same number of frames
    size_t produced = capacity;
    for (size_t channel = 0; channel < mResamplers.size(); ++channel) {
        std::vector<float>& out = output[channel];
        out.resize(start + capacity);

        size_t consumed = 0;
        size_t written = 0;
        while (consumed < frames && written < capacity) {
            const auto [used, made] = mResamplers[channel]->Process(factor, input[channel] + consumed, frames - consumed, false,
                                                                    out.data() + start + written, capacity - written);
            consumed += used;
            written += made;
            if (used == 0 && made == 0) {
                break;
            }
        }
        produced = std::min(produced, written);
    }

    for (std::vector<float>& out : output) {
        out.resize(start + produced);
    }
}

size_t PitchShiftingStretcher::OutputLatencyFrames(double) const
{
    return 0;
}

double PitchShiftingStretcher::PendingOutputFrames() const
{
    return 0.0;
}

size_t PitchPreservingStretcher::WindowFrames(double sampleRate)
{
    return static_cast<size_t>(FftSize(sampleRate));
}

size_t PitchPreservingStretcher::OutputLatencyFrames(double sampleRate, double speed)
{
    //! NOTE As staffpad::TimeAndPitch::getLatencySamplesForStretchRatio tells it
    const double window = static_cast<double>(FftSize(sampleRate));
    const double latency = window - window / 4.0 + 3.0;
    const double stretch = 1.0 / std::clamp(speed, minSpeed, maxSpeed);
    const double share = stretch < 1.0 ? 1.0 / 3.0 : 2.0 / 3.0;
    return static_cast<size_t>(latency * (stretch * share + (1.0 - share)));
}

PitchPreservingStretcher::PitchPreservingStretcher(double sampleRate, size_t numChannels)
    : mSampleRate(sampleRate)
{
    const int fftSize = FftSize(sampleRate);
    for (size_t channel = 0; channel < numChannels; channel += 2) {
        Group group;
        group.firstChannel = channel;
        group.numChannels = std::min<size_t>(2, numChannels - channel);
        group.timeAndPitch = std::make_unique<staffpad::TimeAndPitch>(fftSize);
        group.timeAndPitch->setup(static_cast<int>(group.numChannels), maxBlockSize);
        mGroups.push_back(std::move(group));
    }

    mScratch.resize(2);
    for (std::vector<float>& scratch : mScratch) {
        scratch.resize(maxBlockSize);
    }

    SetSpeed(1.0);
}

PitchPreservingStretcher::~PitchPreservingStretcher() = default;

void PitchPreservingStretcher::SetSpeed(double speed)
{
    speed = std::clamp(speed, minSpeed, maxSpeed);
    if (speed == mSpeed) {
        return;
    }
    mSpeed = speed;
    for (Group& group : mGroups) {
        group.timeAndPitch->setTimeStretchAndPitchFactor(1.0 / mSpeed, 1.0);
    }
}

void PitchPreservingStretcher::Process(const float* const* input, size_t frames, Channels& output)
{
    for (Group& group : mGroups) {
        staffpad::TimeAndPitch& timeAndPitch = *group.timeAndPitch;

        auto retrieve = [&]() {
            int available = timeAndPitch.getNumAvailableOutputSamples();
            while (available > 0) {
                const int count = std::min(available, maxBlockSize);
                float* scratch[2] = { mScratch[0].data(), mScratch[1].data() };
                timeAndPitch.retrieveAudio(scratch, count);
                for (size_t i = 0; i < group.numChannels; ++i) {
                    std::vector<float>& out = output[group.firstChannel + i];
                    const size_t start = out.size();
                    out.insert(out.end(), scratch[i], scratch[i] + count);
                    for (size_t k = start; k < out.size(); ++k) {
                        out[k] /= stretcherGain;
                    }
                }
                available -= count;
            }
        };

        //! NOTE Fed up to the next analysis only, and emptied after it: what is ready has no more room than that
        size_t fed = 0;
        while (fed < frames) {
            const int toNextHop = std::max(1, timeAndPitch.getSamplesToNextHop());
            const int count = static_cast<int>(std::min<size_t>({ frames - fed, static_cast<size_t>(toNextHop),
                                                                  static_cast<size_t>(maxBlockSize) }));
            const float* in[2] = { input[group.firstChannel] + fed,
                                   group.numChannels > 1 ? input[group.firstChannel + 1] + fed : nullptr };
            timeAndPitch.feedAudio(in, count);
            fed += count;
            retrieve();
        }
    }
}

size_t PitchPreservingStretcher::OutputLatencyFrames(double speed) const
{
    return OutputLatencyFrames(mSampleRate, speed);
}

double PitchPreservingStretcher::PendingOutputFrames() const
{
    if (mGroups.empty()) {
        return 0.0;
    }
    //! NOTE The stretching processes a hop of frames at a time: fewer when playing slower
    const double stretch = 1.0 / mSpeed;
    const double hop = FftSize(mSampleRate) / (4.0 * std::max(1.0, stretch));
    const double pending = std::ceil(hop) + 1.0 - mGroups.front().timeAndPitch->getSamplesToNextHop();
    return std::max(0.0, pending) * stretch;
}
