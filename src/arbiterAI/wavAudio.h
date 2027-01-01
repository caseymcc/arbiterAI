#ifndef _ARBITERAI_WAVAUDIO_H_
#define _ARBITERAI_WAVAUDIO_H_

#include <cstdint>
#include <string>
#include <vector>

namespace arbiterAI
{

/// Decode a 16-bit PCM WAV to mono float at sampleRate. Channels are averaged and
/// other rates are resampled with a windowed-sinc low-pass filter.
/// @return false, with the reason in error, when the bytes are not such a WAV.
bool decodeWav(const std::vector<uint8_t> &bytes, int sampleRate, std::vector<float> &samples,
    std::string &error);

/// Convert mono float samples to little-endian 16-bit PCM, clipping to [-1, 1].
std::vector<uint8_t> encodePcm16(const float *samples, size_t count);

/// Encode mono float samples as a 16-bit PCM WAV.
std::vector<uint8_t> encodeWav(const float *samples, size_t count, int sampleRate);

} // namespace arbiterAI

#endif//_ARBITERAI_WAVAUDIO_H_
