#ifndef _ARBITERAI_SMALLIMAGEFIXTURES_H_
#define _ARBITERAI_SMALLIMAGEFIXTURES_H_

#include "imageHeaderFixtures.h"
#include <zlib.h>

namespace arbiterAI
{
namespace imageFixtures
{

// Complete low-area RGB image for integration tests, safe even if a guard is removed.
inline ContentPart widePng()
{
    ContentPart part=png(8193, 1);
    part.imageData.resize(8);
    std::vector<uint8_t> ihdr={'I', 'H', 'D', 'R'};
    appendBigEndian(ihdr, 8193);
    appendBigEndian(ihdr, 1);
    ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});
    appendPngChunk(part.imageData, ihdr);
    std::vector<uint8_t> raw(1+8193*3, 0);
    uLongf length=compressBound(raw.size());
    std::vector<uint8_t> compressed(length);
    if(compress2(compressed.data(), &length, raw.data(), raw.size(), Z_BEST_SPEED)!=Z_OK)
        return {};
    compressed.resize(length);
    std::vector<uint8_t> idat={'I', 'D', 'A', 'T'};
    idat.insert(idat.end(), compressed.begin(), compressed.end());
    appendPngChunk(part.imageData, idat);
    appendPngChunk(part.imageData, {'I', 'E', 'N', 'D'});
    return part;
}

} // namespace imageFixtures
} // namespace arbiterAI
#endif
