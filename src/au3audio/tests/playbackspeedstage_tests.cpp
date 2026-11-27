/*
 * Audacity: A Digital Audio Editor
 */
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <vector>

#include <gtest/gtest.h>

#include "au3-time-and-pitch/PlaybackSpeedStage.h"
#include "au3-time-and-pitch/PlaybackStretchers.h"

namespace au::au3audio {
namespace {
constexpr double sampleRate = 44100.0;
constexpr double toneFrequency = 440.0;
constexpr size_t blockSize = 512;
constexpr size_t toneFrames = 4 * 44100;
constexpr float toneRms = 0.3536f;

//! A short sound every half a second, to tell where in the source the output is
constexpr long long burstSpacing = 22050;
constexpr long long burstLength = 1323;

float toneOf(const double frequency, const long long position)
{
    return static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * frequency * position / sampleRate));
}

float toneAt(const long long position)
{
    return toneOf(toneFrequency, position);
}

//! Not a steady sound: two tones that are not in tune, and a click now and then
float musicAt(const long long position)
{
    const double click = position % 7919 < 40 ? 0.3 * std::exp(-(position % 7919) / 8.0) : 0.0;
    return static_cast<float>(0.5 * toneOf(220.0, position) + 0.3 * toneOf(1234.5, position) + click);
}

float burstsAt(const long long position)
{
    const long long inBurst = position % burstSpacing;
    if (position < 0 || inBurst >= burstLength) {
        return 0.0f;
    }
    const double window = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * inBurst / burstLength);
    return static_cast<float>(0.8 * window * std::sin(2.0 * std::numbers::pi * 1000.0 * position / sampleRate));
}

long long burstCenter(const long long index)
{
    return index * burstSpacing + burstLength / 2;
}

std::vector<float> tone(const size_t frames)
{
    std::vector<float> samples(frames);
    for (size_t i = 0; i < frames; ++i) {
        samples[i] = toneAt(static_cast<long long>(i));
    }
    return samples;
}

//! The frequency of a tone in the middle half of the samples, from how often it goes up through zero
double frequencyOf(const std::vector<float>& samples)
{
    const size_t from = samples.size() / 4;
    const size_t to = samples.size() * 3 / 4;
    size_t crossings = 0;
    for (size_t i = from + 1; i < to; ++i) {
        if (samples[i - 1] < 0.0f && samples[i] >= 0.0f) {
            ++crossings;
        }
    }
    return crossings * sampleRate / (to - from);
}

double rmsOf(const std::vector<float>& samples, const size_t from, const size_t count)
{
    double sum = 0.0;
    for (size_t i = from; i < from + count; ++i) {
        sum += samples[i] * samples[i];
    }
    return std::sqrt(sum / count);
}

IStretcher::Channels stretched(IStretcher& stretcher, const std::vector<float>& input, const size_t numChannels)
{
    IStretcher::Channels output(numChannels);
    for (size_t pos = 0; pos < input.size(); pos += blockSize) {
        const std::vector<const float*> channels(numChannels, input.data() + pos);
        stretcher.Process(channels.data(), std::min(blockSize, input.size() - pos), output);
    }
    return output;
}

//! Does with the stage what AudioIO does: counts frames to play, mixes as many as the stage asks for from where
//! the mix is, counts the frames the stage made beyond that, and takes what the stage gives
class Player
{
public:
    explicit Player(std::function<float(long long)> source, const bool preservePitch)
        : m_source(std::move(source))
    {
        m_stage.SetPreservePitch(preservePitch);
        m_stage.Init(sampleRate, 2, true);
    }

    PlaybackSpeedStage& stage() { return m_stage; }
    const std::vector<float>& output() const { return m_output; }
    size_t counted() const { return m_counted; }
    size_t uncounted() const { return m_uncounted; }
    long long mixed() const { return m_mixPosition; }
    double playPosition() const { return m_playPosition; }

    void play(const size_t outputFrames, const double speed, const size_t passFrames = blockSize)
    {
        for (size_t done = 0; done < outputFrames; done += passFrames) {
            pass(std::min(passFrames, outputFrames - done), speed);
        }
    }

    //! As when the policy puts the mix elsewhere at the end of a pass, for a loop. The stage is not told.
    void playAndJumpTo(const size_t outputFrames, const double speed, const long long position)
    {
        pass(outputFrames, speed, position);
    }

    //! Where in the output the sound from this place of the source plays, by what was counted and by how much
    //! later the stage said it plays
    double expectedAt(const double position) const
    {
        for (auto it = m_passes.rbegin(); it != m_passes.rend(); ++it) {
            if (it->speed > 0.0 && position >= it->playPosition && position < it->playPosition + it->frames * it->speed) {
                return it->counted + (position - it->playPosition) / it->speed + it->latency;
            }
        }
        return -1.0;
    }

    double speedAt(const double position) const
    {
        for (auto it = m_passes.rbegin(); it != m_passes.rend(); ++it) {
            if (it->speed > 0.0 && position >= it->playPosition && position < it->playPosition + it->frames * it->speed) {
                return it->speed;
            }
        }
        return 1.0;
    }

    //! Where in the output the sound around there is, and how loud
    std::pair<double, double> soundAround(const double outputIndex, const double radius) const
    {
        const auto from = static_cast<size_t>(std::max(0.0, outputIndex - radius));
        const auto to = std::min(m_output.size(), static_cast<size_t>(outputIndex + radius));
        double energy = 0.0;
        double weighted = 0.0;
        for (size_t i = from; i < to; ++i) {
            const double e = m_output[i] * m_output[i];
            energy += e;
            weighted += e * i;
        }
        return { energy > 0.0 ? weighted / energy : -1.0, energy };
    }

private:
    struct Pass {
        double playPosition = 0.0;
        size_t counted = 0;
        size_t frames = 0;
        //! 0 for frames during which the place of playback stands still
        double speed = 1.0;
        size_t latency = 0;
    };

    void pass(const size_t outputFrames, const double speed, const long long jumpTo = -1)
    {
        const size_t mixFrames = m_stage.InputFramesFor(outputFrames, speed);

        std::vector<float> mixed(mixFrames);
        for (size_t i = 0; i < mixFrames; ++i) {
            mixed[i] = m_source(m_mixPosition + static_cast<long long>(i));
        }
        const float* channels[2] = { mixed.data(), mixed.data() };
        m_stage.Push(channels, mixFrames, speed);
        const size_t uncounted = m_stage.TakeUncounted(std::numeric_limits<size_t>::max());

        m_passes.push_back({ m_playPosition, m_counted, outputFrames, speed, m_stage.LatencyFrames() });
        m_counted += outputFrames;
        m_playPosition += outputFrames * speed;
        m_mixPosition += static_cast<long long>(mixFrames);
        if (jumpTo >= 0) {
            m_mixPosition = jumpTo;
            m_playPosition = static_cast<double>(jumpTo);
        }

        if (uncounted > 0) {
            m_passes.push_back({ m_playPosition, m_counted, uncounted, 0.0, 0 });
            m_counted += uncounted;
            m_uncounted += uncounted;
        }

        const size_t available = m_stage.Available();
        m_output.insert(m_output.end(), m_stage.Data(0), m_stage.Data(0) + available);
        m_stage.Pop(available);
    }

    PlaybackSpeedStage m_stage;
    std::function<float(long long)> m_source;
    std::vector<Pass> m_passes;
    std::vector<float> m_output;
    long long m_mixPosition = 0;
    double m_playPosition = 0.0;
    size_t m_counted = 0;
    size_t m_uncounted = 0;
};

//! The bursts of the source between two places play where they are expected, within so many frames
void expectBurstsInTime(const Player& player, const long long fromPosition, const long long toPosition, const double tolerance)
{
    size_t found = 0;
    for (long long index = fromPosition / burstSpacing; burstCenter(index) < toPosition; ++index) {
        if (burstCenter(index) < fromPosition) {
            continue;
        }
        const double speed = player.speedAt(static_cast<double>(burstCenter(index)));
        const double expected = player.expectedAt(static_cast<double>(burstCenter(index)));
        //! NOTE Looked for as far around as the burst is long at the speed it plays at
        const double radius = std::max(6000.0, burstLength / speed);
        if (expected < 0.0 || expected + radius > player.output().size()) {
            continue;
        }
        const auto [center, energy] = player.soundAround(expected, radius);
        EXPECT_GT(energy, 1.0) << "burst " << index << " is missing";
        EXPECT_NEAR(center, expected, tolerance / std::min(speed, 1.0)) << "burst " << index << " at speed " << speed;
        ++found;
    }
    EXPECT_GT(found, 0u);
}

//! The output is as loud as the tone all the way, from a place on: no gap, no doubling
void expectSteadyTone(const std::vector<float>& output, const size_t from, const double lowest = 0.8)
{
    constexpr size_t window = 512;
    for (size_t pos = from; pos + window <= output.size(); pos += window) {
        const double rms = rmsOf(output, pos, window);
        ASSERT_GT(rms, toneRms * lowest) << "at " << pos;
        ASSERT_LT(rms, toneRms * 1.2) << "at " << pos;
    }
}

//! How far the output is from the source, played later by so many frames: as a part of how loud the source is
double differenceFromSource(const Player& player, const std::function<float(long long)>& source, const size_t from, const size_t to,
                            const long long later)
{
    double difference = 0.0;
    double loudness = 0.0;
    for (size_t i = from; i < to; ++i) {
        const double expected = source(static_cast<long long>(i) - later);
        difference += (player.output()[i] - expected) * (player.output()[i] - expected);
        loudness += expected * expected;
    }
    return std::sqrt(difference / loudness);
}
}

TEST(PlaybackStretchersTests, PitchShifting_TwiceAsFast_GivesHalfTheFramesAnOctaveHigher)
{
    PitchShiftingStretcher stretcher(2);
    stretcher.SetSpeed(2.0);

    const IStretcher::Channels output = stretched(stretcher, tone(toneFrames), 2);

    EXPECT_EQ(output[0].size(), output[1].size());
    EXPECT_NEAR(static_cast<double>(output[0].size()), toneFrames / 2.0, 2048.0);
    EXPECT_NEAR(frequencyOf(output[0]), toneFrequency * 2.0, toneFrequency * 0.02);
}

TEST(PlaybackStretchersTests, PitchShifting_HalfAsFast_GivesTwiceTheFramesAnOctaveLower)
{
    PitchShiftingStretcher stretcher(1);
    stretcher.SetSpeed(0.5);

    const IStretcher::Channels output = stretched(stretcher, tone(toneFrames), 1);

    EXPECT_NEAR(static_cast<double>(output[0].size()), toneFrames * 2.0, 2048.0);
    EXPECT_NEAR(frequencyOf(output[0]), toneFrequency / 2.0, toneFrequency * 0.02);
}

TEST(PlaybackStretchersTests, PitchPreserving_TwiceAsFast_GivesHalfTheFramesAtTheSamePitch)
{
    PitchPreservingStretcher stretcher(sampleRate, 2);
    stretcher.SetSpeed(2.0);

    const IStretcher::Channels output = stretched(stretcher, tone(toneFrames), 2);

    EXPECT_EQ(output[0].size(), output[1].size());
    EXPECT_NEAR(static_cast<double>(output[0].size()), toneFrames / 2.0, 8192.0);
    EXPECT_NEAR(frequencyOf(output[0]), toneFrequency, toneFrequency * 0.02);
}

TEST(PlaybackStretchersTests, PitchPreserving_HalfAsFast_GivesTwiceTheFramesAtTheSamePitch)
{
    PitchPreservingStretcher stretcher(sampleRate, 1);
    stretcher.SetSpeed(0.5);

    const IStretcher::Channels output = stretched(stretcher, tone(toneFrames), 1);

    EXPECT_NEAR(static_cast<double>(output[0].size()), toneFrames * 2.0, 16384.0);
    EXPECT_NEAR(frequencyOf(output[0]), toneFrequency, toneFrequency * 0.02);
}

TEST(PlaybackStretchersTests, PitchPreserving_AtAnySpeed_IsAsLoudAsWhatItTakes)
{
    for (const double speed : { 0.5, 1.0, 2.0 }) {
        PitchPreservingStretcher stretcher(sampleRate, 1);
        stretcher.SetSpeed(speed);

        const IStretcher::Channels output = stretched(stretcher, tone(toneFrames), 1);

        EXPECT_NEAR(rmsOf(output[0], output[0].size() / 2, 8192), toneRms, toneRms * 0.01) << "speed " << speed;
    }
}

TEST(PlaybackSpeedStageTests, ClampedSpeed_KeepsTheSpeedInRange)
{
    EXPECT_DOUBLE_EQ(PlaybackSpeedStage::ClampedSpeed(0.0), 1.0);
    EXPECT_DOUBLE_EQ(PlaybackSpeedStage::ClampedSpeed(0.001), PlaybackSpeedStage::MinSpeed);
    EXPECT_DOUBLE_EQ(PlaybackSpeedStage::ClampedSpeed(10.0), PlaybackSpeedStage::MaxSpeed);
    EXPECT_DOUBLE_EQ(PlaybackSpeedStage::ClampedSpeed(1.5), 1.5);
}

TEST(PlaybackSpeedStageTests, Init_NotEnabled_IsBypassed)
{
    PlaybackSpeedStage stage;
    stage.Init(sampleRate, 2, false);

    EXPECT_TRUE(stage.Bypassed());
    EXPECT_EQ(stage.InputFramesFor(blockSize, 2.0), blockSize);
    EXPECT_EQ(stage.Available(), 0u);
    EXPECT_EQ(stage.LatencyFrames(), 0u);
}

TEST(PlaybackSpeedStageTests, InputFramesFor_AsksForWhatWasCountedAndNoMore)
{
    for (const bool preservePitch : { false, true }) {
        Player player(toneAt, preservePitch);

        //! [WHEN] Playing at speeds that change
        for (const double speed : { 1.0, 0.37, 3.0, 0.1, 1.0, 2.0, 0.5 }) {
            player.play(40 * blockSize, speed);

            //! [THEN] The mix is where playback was counted to be: never ahead, so that a loop or the end of
            //! playback finds it where it expects it
            ASSERT_NEAR(static_cast<double>(player.mixed()), player.playPosition(), 1.0) << "speed " << speed;
        }
    }
}

TEST(PlaybackSpeedStageTests, Push_AtNormalSpeed_PlaysTheSameLater)
{
    Player player(musicAt, true);

    player.play(toneFrames, 1.0);

    //! [THEN] What plays is what was mixed, as many frames later as the stage says
    const size_t latency = player.stage().LatencyFrames();
    EXPECT_NEAR(static_cast<double>(latency), 0.07 * sampleRate, 0.01 * sampleRate);
    double least = 1.0;
    for (long long later = static_cast<long long>(latency) - 2; later <= static_cast<long long>(latency) + 2; ++later) {
        least = std::min(least, differenceFromSource(player, musicAt, 20000, 120000, later));
    }
    EXPECT_LT(least, 0.001);
}

TEST(PlaybackSpeedStageTests, Push_AtNormalSpeedAfterAnother_PlaysTheSameAgain)
{
    Player player(musicAt, true);

    player.play(100 * blockSize, 1.0);
    player.play(100 * blockSize, 2.0);
    player.play(200 * blockSize, 1.0);

    //! [THEN] Once what was taken in at the other speed has played, the output is the mix again, later by some frames
    double least = 1.0;
    const size_t from = player.output().size() - 60000;
    for (long long later = -8192; later <= 8192; ++later) {
        const long long shift = static_cast<long long>(player.counted()) - static_cast<long long>(player.playPosition()) + later;
        least = std::min(least, differenceFromSource(player, musicAt, from, from + 4000, shift));
    }
    EXPECT_LT(least, 0.001);
}

TEST(PlaybackSpeedStageTests, Push_WithoutPreservingPitch_ChangesThePitchWithTheSpeed)
{
    Player player(toneAt, false);

    player.play(toneFrames / 2, 2.0);

    EXPECT_NEAR(frequencyOf(player.output()), toneFrequency * 2.0, toneFrequency * 0.02);
}

TEST(PlaybackSpeedStageTests, Push_PreservingPitch_KeepsThePitchAtAnySpeed)
{
    for (const double speed : { PlaybackSpeedStage::MinSpeed, 0.03, 0.1, 0.5, 2.0, PlaybackSpeedStage::MaxSpeed }) {
        Player player(toneAt, true);

        player.play(toneFrames, speed);

        EXPECT_NEAR(frequencyOf(player.output()), toneFrequency, toneFrequency * 0.02) << "speed " << speed;
    }
}

TEST(PlaybackSpeedStageTests, Push_GivesNoMoreFramesThanWereCounted)
{
    for (const bool preservePitch : { false, true }) {
        for (const double speed : { 0.25, 0.5, 1.0, 1.5, 2.0, 3.0 }) {
            Player player(toneAt, preservePitch);
            for (int pass = 0; pass < 200; ++pass) {
                player.play(blockSize, speed);
                //! [THEN] Never more than counted, and never far behind
                ASSERT_LE(player.output().size(), player.counted());
                ASSERT_LE(player.counted() - player.output().size(), 2048u) << "speed " << speed << " pass " << pass;
            }
        }
    }
}

TEST(PlaybackSpeedStageTests, Push_PreservingPitch_PlaysAsMuchLaterAsTheStageSays)
{
    for (const double speed : { 0.1, 0.5, 0.75, 1.0, 1.5, 2.0, 3.0 }) {
        Player player(burstsAt, true);

        player.play(static_cast<size_t>(3 * sampleRate / speed), speed);

        //! [THEN] The sounds of the source are in the output where they were counted, later by the latency
        expectBurstsInTime(player, burstSpacing, static_cast<long long>(2 * sampleRate), 0.008 * sampleRate);
    }
}

TEST(PlaybackSpeedStageTests, Push_SpeedSetWhilePlayingSlower_GoesOnWithoutAGap)
{
    Player player(toneAt, true);

    //! [WHEN] The speed changes between speeds below the normal one
    for (const double speed : { 0.75, 0.5, 0.25, 0.5, 0.75 }) {
        player.play(160 * blockSize, speed);
    }

    //! [THEN] After the silence it starts with, the tone neither stops nor doubles
    expectSteadyTone(player.output(), 4 * player.stage().LatencyFrames(), 0.9);
}

TEST(PlaybackSpeedStageTests, Push_SpeedSetToOrFromNormalOrFaster_GetsSofterForAMoment)
{
    //! NOTE The stretcher was not made for its speed to be set while it runs: it starts its phases anew where it
    //! goes from giving out what it takes in to stretching, and where the hop of what it gives out changes.
    //! A tone then gets softer for a few tens of milliseconds. What is held here is that it is not for longer.
    for (const auto& [from, to] : std::vector<std::pair<double, double> > { { 1.0, 2.0 }, { 2.0, 1.0 }, { 1.0, 0.5 }, { 0.5, 1.0 },
             { 2.0, 3.0 }, { 3.0, 2.0 }, { 2.0, 0.5 } }) {
        Player player(toneAt, true);

        player.play(120 * blockSize, from);
        const size_t changedAt = player.output().size();
        player.play(240 * blockSize, to);

        constexpr size_t window = 88;
        size_t soft = 0;
        for (size_t pos = changedAt; pos + window <= player.output().size(); pos += window) {
            soft += rmsOf(player.output(), pos, window) < toneRms * 0.8 ? 1 : 0;
        }
        EXPECT_LE(soft * window / sampleRate, 0.08) << from << " -> " << to;
    }
}

TEST(PlaybackSpeedStageTests, Push_SpeedSetWhilePlaying_LosesNoSound)
{
    Player player(burstsAt, true);

    player.play(static_cast<size_t>(1.2 * sampleRate), 1.0);
    player.play(static_cast<size_t>(1.2 * sampleRate), 2.0);
    player.play(static_cast<size_t>(1.2 * sampleRate), 3.0);
    player.play(static_cast<size_t>(2.4 * sampleRate), 0.5);
    player.play(static_cast<size_t>(2.4 * sampleRate), 1.0);

    //! [THEN] Every sound of the source plays, about when the stage says: one that was taken in before the speed
    //! was set plays at the speed after it, so it can be as much off as the stretcher holds
    expectBurstsInTime(player, burstSpacing, static_cast<long long>(player.playPosition()) - burstSpacing, 0.03 * sampleRate);
}

TEST(PlaybackSpeedStageTests, TakeUncounted_WhenTheSpeedGoesDown_LeavesNothingWaiting)
{
    Player player(toneAt, true);
    player.play(41 * blockSize, 1.0);

    //! [WHEN] The speed goes down a lot: what the stretcher held makes many more frames than were counted for it
    for (int pass = 0; pass < 100; ++pass) {
        player.play(blockSize, 0.1);

        //! [THEN] They are counted and taken at once, so that the next change of speed is not heard late
        ASSERT_EQ(player.stage().Available(), 0u);
        ASSERT_EQ(player.stage().TakeUncounted(std::numeric_limits<size_t>::max()), 0u);
    }
    EXPECT_GT(player.uncounted(), 0u);
}

TEST(PlaybackSpeedStageTests, Push_WhenTheMixJumpsBackForALoop_GoesOnAsOneStream)
{
    for (const double speed : { 0.5, 2.0 }) {
        //! [GIVEN] A loop of a tone that ends where it starts, and a higher tone after it
        constexpr double loopTone = 441.0;
        constexpr long long loopFrames = 10000;
        Player player([](const long long position) { return toneOf(position < loopFrames ? loopTone : 3 * loopTone, position); }, true);

        //! [WHEN] Playing the loop a few times: the mix jumps back each time the end was counted, and the stage is not told
        constexpr size_t passFrames = 500;
        for (int loop = 0; loop < 6; ++loop) {
            const auto passes = static_cast<size_t>(loopFrames / (passFrames * speed));
            player.play((passes - 1) * passFrames, speed, passFrames);
            player.playAndJumpTo(passFrames, speed, 0);
        }

        //! [THEN] The tone goes on as if it never ended, and nothing of what follows the loop plays
        expectSteadyTone(player.output(), 2 * player.stage().LatencyFrames(), 0.95);
        EXPECT_NEAR(frequencyOf(player.output()), loopTone, loopTone * 0.01) << "speed " << speed;
    }
}

TEST(PlaybackSpeedStageTests, Push_SilenceAfterTheEndOfTheSource_PlaysItsLastSound)
{
    for (const double speed : { 0.5, 1.0, 2.0 }) {
        //! [GIVEN] A source that ends right after a sound
        const long long end = 4 * burstSpacing + burstLength;
        Player player([end](const long long position) { return position < end ? burstsAt(position) : 0.0f; }, true);

        //! [WHEN] Playing goes on for as long as the latency after the end, as it does until the last frame counted was heard
        player.play(static_cast<size_t>(end / speed), speed);
        player.play(player.stage().LatencyFrames() + 8192, speed);

        //! [THEN] The last sound is there
        expectBurstsInTime(player, 4 * burstSpacing, end, 0.008 * sampleRate);
    }
}

TEST(PlaybackSpeedStageTests, Push_WayOfStretchingSetWhilePlaying_KeepsCounting)
{
    Player player(toneAt, true);

    player.play(80 * blockSize, 2.0);
    player.stage().SetPreservePitch(false);
    player.play(80 * blockSize, 2.0);

    EXPECT_LE(player.output().size(), player.counted());
    EXPECT_LE(player.counted() - player.output().size(), 2048u);
    const std::vector<float> end(player.output().end() - 20 * blockSize, player.output().end());
    EXPECT_NEAR(frequencyOf(end), toneFrequency * 2.0, toneFrequency * 0.04);
}

TEST(PlaybackSpeedStageTests, RequestReset_DropsWhatWasNotTakenYet)
{
    Player player(toneAt, true);
    player.play(20 * blockSize, 0.5);

    player.stage().RequestReset();

    EXPECT_EQ(player.stage().InputFramesFor(0, 1.0), 0u);
    EXPECT_EQ(player.stage().Available(), 0u);
    EXPECT_EQ(player.stage().TakeUncounted(std::numeric_limits<size_t>::max()), 0u);
}

TEST(PlaybackSpeedStageTests, ConformForMeter_KeepsThePeaks)
{
    std::vector<float> input(1000, 0.1f);
    input[700] = -0.9f;
    std::vector<float> output;

    PlaybackSpeedStage::ConformForMeter(input.data(), input.size(), output, 100);
    ASSERT_EQ(output.size(), 100u);
    EXPECT_FLOAT_EQ(output[70], -0.9f);
    EXPECT_FLOAT_EQ(output[69], 0.1f);

    PlaybackSpeedStage::ConformForMeter(input.data(), 10, output, 25);
    ASSERT_EQ(output.size(), 25u);
    EXPECT_FLOAT_EQ(output[24], 0.1f);

    PlaybackSpeedStage::ConformForMeter(input.data(), 0, output, 8);
    EXPECT_EQ(output, std::vector<float>(8, 0.0f));
}
}
