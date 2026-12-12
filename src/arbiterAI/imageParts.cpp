#include "arbiterAI.h"

#include <cstring>

#ifdef ARBITERAI_ENABLE_LLAMA
#include <mtmd-helper.h>
#endif

namespace arbiterAI
{

bool checkImageParts(const std::vector<Message> &messages, std::string &error)
{
    error.clear();
    size_t imageIndex=0;
    for(const Message &message:messages)
    {
        for(const ContentPart &part:message.parts)
        {
            if(part.type != "image")
                continue;

            const std::string image="Image #"+std::to_string(++imageIndex);
            if(imageIndex > kMaxImageParts)
            {
                error=image+" exceeds the request limit of "+std::to_string(kMaxImageParts)+" images";
                return false;
            }
            if(part.imageData.size() > kMaxImagePartBytes)
            {
                error=image+" exceeds the encoded file limit of 20 MiB ("
                    +std::to_string(kMaxImagePartBytes)+" bytes after base64 decoding)";
                return false;
            }

            const std::vector<uint8_t> &data=part.imageData;
            const bool png=data.size() >= 8
                && std::memcmp(data.data(), "\x89PNG\r\n\x1a\n", 8) == 0;
            const bool jpeg=data.size() >= 3
                && data[0] == 0xff && data[1] == 0xd8 && data[2] == 0xff;
            if(!png && !jpeg)
            {
                error=image+" has unsupported format: only PNG or JPEG image bytes are allowed";
                return false;
            }
        }
    }

    imageIndex=0;
    uint64_t totalPixels=0;
    for(const Message &message:messages)
    {
        for(const ContentPart &part:message.parts)
        {
            if(part.type != "image")
                continue;

            const std::string image="Image #"+std::to_string(++imageIndex);
#ifdef ARBITERAI_ENABLE_LLAMA
            mtmd_helper_media_meta meta{};
            // The helper otherwise falls back to video/ffprobe on malformed
            // images. An empty custom decoder disables that path entirely.
            const mtmd_helper_video_decoder noVideo{};
            mtmd_helper_init_opt opt=mtmd_helper_init_opt_default();
            opt.video_params.decoder=&noVideo;
            const int32_t result=mtmd_helper_get_media_meta(part.imageData.data(),
                part.imageData.size(), opt, &meta);
            if(result != 0 || meta.type != MTMD_HELPER_MEDIA_TYPE_IMAGE
                || meta.width == 0 || meta.height == 0)
            {
                error=image+" has invalid PNG/JPEG image metadata (missing or invalid dimensions)";
                return false;
            }
            if(meta.width > kMaxImageSide || meta.height > kMaxImageSide)
            {
                error=image+" dimensions "+std::to_string(meta.width)+"×"
                    +std::to_string(meta.height)+" exceed the "
                    +std::to_string(kMaxImageSide)+" pixel limit per side";
                return false;
            }
            // Widen before multiplying. Bounded sides and subtraction keep both
            // multiplication and accumulation safe, including on 32-bit hosts.
            const uint64_t pixels=uint64_t(meta.width)*uint64_t(meta.height);
            if(pixels > kMaxImagePixels-totalPixels)
            {
                error=image+" exceeds the request total of "+std::to_string(kMaxImagePixels)
                    +" declared image pixels";
                return false;
            }
            totalPixels+=pixels;
#else
            (void)totalPixels;
            error=image+" metadata validation requires llama support";
            return false;
#endif
        }
    }
    return true;
}

} // namespace arbiterAI
