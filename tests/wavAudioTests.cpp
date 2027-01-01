#include "arbiterAI/wavAudio.h"

#include <gtest/gtest.h>

#include <cmath>

namespace arbiterAI
{
namespace
{

constexpr double Pi=3.14159265358979323846;

std::vector<float> tone(double frequency, int sampleRate, double seconds)
{
    std::vector<float> samples(static_cast<size_t>(sampleRate*seconds));

    for(size_t i=0; i<samples.size(); ++i)
    {
        samples[i]=static_cast<float>(0.5*std::sin(2.0*Pi*frequency*i/sampleRate));
    }
    return samples;
}

double level(const std::vector<float> &samples)
{
    double sum=0.0;

    for(size_t i=samples.size()/4; i<samples.size()*3/4; ++i)
    {
        sum+=samples[i]*samples[i];
    }
    return std::sqrt(sum/(samples.size()/2));
}

} // namespace

TEST(WavAudioTest, RoundTripsAtTheSameRate)
{
    const std::vector<float> input=tone(440.0, 24000, 0.5);
    std::vector<float> output;
    std::string error;

    ASSERT_TRUE(decodeWav(encodeWav(input.data(), input.size(), 24000), 24000, output, error))<<error;
    ASSERT_EQ(output.size(), input.size());
    for(size_t i=0; i<input.size(); ++i)
    {
        ASSERT_NEAR(output[i], input[i], 1e-4);
    }
}

TEST(WavAudioTest, ResamplesInBandToneWithoutChangingIt)
{
    for(int rate:{16000, 44100, 48000})
    {
        SCOPED_TRACE(rate);

        const std::vector<float> input=tone(1000.0, rate, 0.5);
        const std::vector<float> expected=tone(1000.0, 24000, 0.5);
        std::vector<float> output;
        std::string error;

        ASSERT_TRUE(decodeWav(encodeWav(input.data(), input.size(), rate), 24000, output, error))<<error;
        ASSERT_NEAR(static_cast<double>(output.size()), static_cast<double>(expected.size()), 1.0);
        for(size_t i=1000; i<output.size()-1000; ++i)
        {
            ASSERT_NEAR(output[i], expected[i], 0.01)<<i;
        }
    }
}

// 18 kHz does not exist at 24 kHz; plain interpolation would fold it to 6 kHz.
TEST(WavAudioTest, DownsamplingRemovesTonesAboveTheNewLimit)
{
    const std::vector<float> input=tone(18000.0, 48000, 0.5);
    std::vector<float> output;
    std::string error;

    ASSERT_TRUE(decodeWav(encodeWav(input.data(), input.size(), 48000), 24000, output, error))<<error;
    EXPECT_LT(level(output), 0.01);
}

TEST(WavAudioTest, RejectsOtherAndTruncatedData)
{
    std::vector<float> samples;
    std::string error;
    const std::vector<float> input=tone(440.0, 24000, 0.1);
    const std::vector<uint8_t> wav=encodeWav(input.data(), input.size(), 24000);

    EXPECT_FALSE(decodeWav({}, 24000, samples, error));
    EXPECT_FALSE(decodeWav({'I', 'D', '3', 4, 0, 0, 0, 0, 0, 0, 0, 0, 0}, 24000, samples, error));
    for(size_t size=0; size<44; ++size)
    {
        EXPECT_FALSE(decodeWav(std::vector<uint8_t>(wav.begin(), wav.begin()+size), 24000, samples, error))<<size;
    }

    std::vector<uint8_t> eightBit=wav;
    eightBit[34]=8;
    EXPECT_FALSE(decodeWav(eightBit, 24000, samples, error));
    EXPECT_FALSE(error.empty());
}

} // namespace arbiterAI
