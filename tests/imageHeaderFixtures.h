#ifndef _ARBITERAI_IMAGEHEADERFIXTURES_H_
#define _ARBITERAI_IMAGEHEADERFIXTURES_H_

#include "arbiterAI/arbiterAI.h"

namespace arbiterAI
{
namespace imageFixtures
{

inline void appendBigEndian(std::vector<uint8_t> &bytes, uint32_t value)
{
    for(int shift=24; shift >= 0; shift-=8)
        bytes.push_back(uint8_t(value >> shift));
}

inline void appendPngChunk(std::vector<uint8_t> &bytes, const std::vector<uint8_t> &chunk)
{
    appendBigEndian(bytes, uint32_t(chunk.size()-4));
    uint32_t crc=0xffffffff;
    for(uint8_t byte:chunk)
    {
        bytes.push_back(byte);
        crc^=byte;
        for(int bit=0; bit < 8; ++bit)
            crc=(crc >> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
    }
    appendBigEndian(bytes, ~crc);
}

// Header-only fixtures. Never send these to bitmap decoding or inference.
inline ContentPart png(uint32_t width, uint32_t height)
{
    ContentPart part;
    part.type="image";
    part.mimeType="image/png";
    part.imageData={0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    std::vector<uint8_t> ihdr={'I', 'H', 'D', 'R'};
    appendBigEndian(ihdr, width);
    appendBigEndian(ihdr, height);
    ihdr.insert(ihdr.end(), {8, 0, 0, 0, 0});
    appendPngChunk(part.imageData, ihdr);
    appendPngChunk(part.imageData, {'I', 'E', 'N', 'D'});
    return part;
}

inline ContentPart jpeg(uint32_t width, uint32_t height)
{
    ContentPart part;
    part.type="image";
    part.mimeType="image/jpeg";
    part.imageData={0xff, 0xd8, 0xff, 0xc0, 0, 17, 8,
        uint8_t(height >> 8), uint8_t(height), uint8_t(width >> 8), uint8_t(width),
        3, 1, 0x11, 0, 2, 0x11, 0, 3, 0x11, 0,
        0xff, 0xda, 0, 12, 3, 1, 0, 2, 0, 3, 0, 0, 63, 0};
    return part;
}

inline Message message(std::vector<ContentPart> parts)
{
    Message result;
    result.role="user";
    result.parts=std::move(parts);
    return result;
}

} // namespace imageFixtures
} // namespace arbiterAI

#endif
