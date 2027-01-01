#include "arbiterAI/wavAudio.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace arbiterAI
{
namespace
{

constexpr double Pi=3.14159265358979323846;
constexpr int SincZeroCrossings=16;
constexpr uint16_t FormatPcm=1;
constexpr uint16_t FormatExtensible=0xFFFE;

uint32_t readLittleEndian(const std::vector<uint8_t> &bytes, size_t offset, size_t width)
{
    uint32_t value=0;

    for(size_t i=0; i<width; ++i)
    {
        value|=static_cast<uint32_t>(bytes[offset+i])<<(8*i);
    }
    return value;
}

void appendLittleEndian(std::vector<uint8_t> &bytes, uint32_t value, size_t width)
{
    for(size_t i=0; i<width; ++i)
    {
        bytes.push_back(static_cast<uint8_t>(value>>(8*i)));
    }
}

void appendText(std::vector<uint8_t> &bytes, const char *text)
{
    bytes.insert(bytes.end(), text, text+std::strlen(text));
}

std::vector<float> resample(const std::vector<float> &input, int inputRate, int outputRate)
{
    const double step=static_cast<double>(inputRate)/outputRate;
    const double cutoff=std::min(1.0, 1.0/step);
    const double radius=SincZeroCrossings/cutoff;
    const int64_t inputCount=static_cast<int64_t>(input.size());
    std::vector<float> output(static_cast<size_t>(input.size()/step));

    for(size_t i=0; i<output.size(); ++i)
    {
        const double center=i*step;
        const int64_t first=std::max<int64_t>(0, static_cast<int64_t>(std::ceil(center-radius)));
        const int64_t last=std::min<int64_t>(inputCount-1, static_cast<int64_t>(std::floor(center+radius)));
        double sum=0.0;
        double weightSum=0.0;

        for(int64_t j=first; j<=last; ++j)
        {
            const double distance=j-center;
            const double x=Pi*distance*cutoff;
            const double sinc=std::abs(x)<1e-9 ? 1.0 : std::sin(x)/x;
            const double weight=sinc*(0.5+0.5*std::cos(Pi*distance/radius));

            sum+=weight*input[static_cast<size_t>(j)];
            weightSum+=weight;
        }
        output[i]=weightSum!=0.0 ? static_cast<float>(sum/weightSum) : 0.0f;
    }
    return output;
}

} // namespace

bool decodeWav(const std::vector<uint8_t> &bytes, int sampleRate, std::vector<float> &samples,
    std::string &error)
{
    if(bytes.size()<12 || std::memcmp(bytes.data(), "RIFF", 4)!=0
        || std::memcmp(bytes.data()+8, "WAVE", 4)!=0)
    {
        error="expected a WAV (RIFF/WAVE) file";
        return false;
    }

    uint32_t format=0;
    uint32_t channels=0;
    uint32_t inputRate=0;
    uint32_t bits=0;
    size_t dataOffset=0;
    size_t dataSize=0;
    size_t position=12;

    while(position+8<=bytes.size())
    {
        const uint8_t *id=bytes.data()+position;
        const size_t chunkSize=readLittleEndian(bytes, position+4, 4);
        const size_t body=position+8;

        if(std::memcmp(id, "fmt ", 4)==0 && chunkSize>=16 && body+16<=bytes.size())
        {
            format=readLittleEndian(bytes, body, 2);
            channels=readLittleEndian(bytes, body+2, 2);
            inputRate=readLittleEndian(bytes, body+4, 4);
            bits=readLittleEndian(bytes, body+14, 2);
            if(format==FormatExtensible && chunkSize>=26 && body+26<=bytes.size())
            {
                format=readLittleEndian(bytes, body+24, 2);
            }
        }
        else if(std::memcmp(id, "data", 4)==0)
        {
            dataOffset=body;
            dataSize=std::min(chunkSize, bytes.size()-body);
        }
        position=body+chunkSize+(chunkSize&1);
    }

    if(format!=FormatPcm || bits!=16 || channels==0 || inputRate<4000 || inputRate>384000)
    {
        error="expected an uncompressed 16-bit PCM WAV";
        return false;
    }

    const size_t frames=dataSize/2/channels;

    if(frames==0)
    {
        error="the WAV holds no audio";
        return false;
    }

    std::vector<float> mono(frames);

    for(size_t frame=0; frame<frames; ++frame)
    {
        float sum=0.0f;

        for(uint32_t channel=0; channel<channels; ++channel)
        {
            const size_t offset=dataOffset+(frame*channels+channel)*2;

            sum+=static_cast<int16_t>(readLittleEndian(bytes, offset, 2))/32768.0f;
        }
        mono[frame]=sum/channels;
    }

    samples=static_cast<int>(inputRate)==sampleRate ? std::move(mono)
        : resample(mono, static_cast<int>(inputRate), sampleRate);
    return true;
}

std::vector<uint8_t> encodePcm16(const float *samples, size_t count)
{
    std::vector<uint8_t> bytes;

    bytes.reserve(count*2);
    for(size_t i=0; i<count; ++i)
    {
        const float clipped=std::max(-1.0f, std::min(1.0f, samples[i]));

        appendLittleEndian(bytes, static_cast<uint32_t>(std::lrint(clipped*32767.0f)), 2);
    }
    return bytes;
}

std::vector<uint8_t> encodeWav(const float *samples, size_t count, int sampleRate)
{
    const std::vector<uint8_t> pcm=encodePcm16(samples, count);
    const uint32_t dataSize=static_cast<uint32_t>(pcm.size());
    std::vector<uint8_t> wav;

    wav.reserve(44+pcm.size());
    appendText(wav, "RIFF");
    appendLittleEndian(wav, 36+dataSize, 4);
    appendText(wav, "WAVEfmt ");
    appendLittleEndian(wav, 16, 4);
    appendLittleEndian(wav, FormatPcm, 2);
    appendLittleEndian(wav, 1, 2);
    appendLittleEndian(wav, static_cast<uint32_t>(sampleRate), 4);
    appendLittleEndian(wav, static_cast<uint32_t>(sampleRate)*2, 4);
    appendLittleEndian(wav, 2, 2);
    appendLittleEndian(wav, 16, 2);
    appendText(wav, "data");
    appendLittleEndian(wav, dataSize, 4);
    wav.insert(wav.end(), pcm.begin(), pcm.end());
    return wav;
}

} // namespace arbiterAI
