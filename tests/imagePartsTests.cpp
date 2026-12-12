#include <gtest/gtest.h>

#include "imageHeaderFixtures.h"

namespace arbiterAI
{
namespace
{

using imageFixtures::message;
using imageFixtures::png;
using imageFixtures::jpeg;

TEST(ImagePartsTest, TextOnlyClearsDiagnostic)
{
    std::string error="previous error";
    Message text;
    text.content="hello";
    text.parts.push_back({"text", "hello", {}, {}});
    EXPECT_TRUE(checkImageParts({text}, error));
    EXPECT_TRUE(error.empty());
}

TEST(ImagePartsTest, RejectsUnsupportedBytesRegardlessOfMime)
{
    const std::vector<std::vector<uint8_t>> formats={
        {}, {0x89, 'P', 'N', 'G'}, {0xff, 0xd8},
        {'R', 'I', 'F', 'F', 36, 0, 0, 0, 'W', 'A', 'V', 'E'},
        {'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0, 0, 0},
        {'B', 'M', 54, 0, 0, 0}, {'8', 'B', 'P', 'S'},
        {'#', '?', 'R', 'A', 'D', 'I', 'A', 'N', 'C', 'E'},
        {'P', '6', '\n', '1', ' ', '1', '\n', '2', '5', '5', '\n'},
        {0, 0, 2, 0, 0, 0}, {'?', '?', '?'},
        {0, 0, 0, 20, 'f', 't', 'y', 'p', 'i', 's', 'o', 'm'}
    };
    for(const std::vector<uint8_t> &bytes:formats)
    {
        ContentPart part=png(1, 1);
        part.imageData=bytes;
        std::string error;
        EXPECT_FALSE(checkImageParts({message({part})}, error));
        EXPECT_EQ(error, "Image #1 has unsupported format: only PNG or JPEG image bytes are allowed");
    }
}

TEST(ImagePartsTest, RejectsHandBuiltEncodedPartOverLimit)
{
    ContentPart part=png(1, 1);
    part.imageData.resize(kMaxImagePartBytes+1);
    std::string error;
    EXPECT_FALSE(checkImageParts({message({part})}, error));
    EXPECT_EQ(error, "Image #1 exceeds the encoded file limit of 20 MiB (20971520 bytes after base64 decoding)");
}

TEST(ImagePartsTest, RejectsCountAcrossMessagesBeforeMetadata)
{
    std::vector<Message> messages;
    for(size_t i=0; i < 33; ++i)
        messages.push_back(message({png(1, 1)}));
    std::string error;
    EXPECT_FALSE(checkImageParts(messages, error));
    EXPECT_EQ(error, "Image #33 exceeds the request limit of 32 images");
    // A malformed earlier header must not reach a metadata probe first.
    messages.front().parts.front().imageData.resize(8);
    EXPECT_FALSE(checkImageParts(messages, error));
    EXPECT_EQ(error, "Image #33 exceeds the request limit of 32 images");
}

TEST(ImagePartsTest, ChecksAllCheapBoundsBeforeMetadata)
{
    ContentPart malformed=png(1, 1);
    malformed.imageData.resize(8);
    ContentPart invalid=png(1, 1);
    invalid.imageData={'G', 'I', 'F', '8', '9', 'a'};
    std::string error;
    EXPECT_FALSE(checkImageParts({message({malformed}), message({invalid})}, error));
    EXPECT_EQ(error, "Image #2 has unsupported format: only PNG or JPEG image bytes are allowed");
    invalid.imageData.resize(kMaxImagePartBytes+1);
    EXPECT_FALSE(checkImageParts({message({malformed}), message({invalid})}, error));
    EXPECT_EQ(error, "Image #2 exceeds the encoded file limit of 20 MiB (20971520 bytes after base64 decoding)");
}

#ifdef ARBITERAI_ENABLE_LLAMA

TEST(ImagePartsTest, RejectsOversizedSidesForBothFormats)
{
    for(const std::pair<uint32_t, uint32_t> size:
        {std::make_pair(20000u, 20000u), {8193u, 1u}, {1u, 8193u}})
    {
        for(const ContentPart &part:{png(size.first, size.second), jpeg(size.first, size.second)})
        {
            SCOPED_TRACE(part.mimeType);
            std::string error;
            EXPECT_FALSE(checkImageParts({message({png(1, 1)}), message({part})}, error));
            EXPECT_EQ(error, "Image #2 dimensions "+std::to_string(size.first)+"×"
                +std::to_string(size.second)+" exceed the 8192 pixel limit per side");
        }
    }
}

TEST(ImagePartsTest, AcceptsSideBoundaryHeadersForBothFormats)
{
    for(const ContentPart &part:{png(8192, 1), png(1, 8192), jpeg(8192, 1), jpeg(1, 8192)})
    {
        std::string error;
        EXPECT_TRUE(checkImageParts({message({part})}, error))<<error;
    }
}

TEST(ImagePartsTest, RejectsAggregatePixelsAcrossHistory)
{
    std::string error;
    EXPECT_FALSE(checkImageParts({message({png(8192, 8192)}), message({jpeg(1, 1)})}, error));
    EXPECT_EQ(error, "Image #2 exceeds the request total of 67108864 declared image pixels");
}

TEST(ImagePartsTest, AcceptsExactAggregatePixelsAcrossHistory)
{
    std::string error;
    EXPECT_TRUE(checkImageParts({message({png(8192, 4096)}), message({jpeg(8192, 4096)})}, error))<<error;
}

TEST(ImagePartsTest, AcceptsMaxAreaHeaderWithoutPixels)
{
    for(const ContentPart &part:{png(8192, 8192), jpeg(8192, 8192)})
    {
        ASSERT_LT(part.imageData.size(), 100u);
        std::string error;
        EXPECT_TRUE(checkImageParts({message({part})}, error))<<error;
    }
}

TEST(ImagePartsTest, AcceptsCountBoundaryAcrossMessages)
{
    std::vector<Message> messages;
    for(size_t i=0; i < 32; ++i)
        messages.push_back(message({png(1, 1)}));
    std::string error;
    EXPECT_TRUE(checkImageParts(messages, error))<<error;
}

TEST(ImagePartsTest, AcceptsActualPngJpegRegardlessOfMime)
{
    for(ContentPart part:{png(1, 1), jpeg(1, 1)})
    {
        part.mimeType="image/gif";
        std::string error;
        EXPECT_TRUE(checkImageParts({message({part})}, error))<<error;
    }
}

TEST(ImagePartsTest, RejectsInvalidOrTruncatedMetadata)
{
    std::vector<ContentPart> parts={png(0, 1), png(1, 0), jpeg(0, 1), jpeg(1, 0),
        png(1, 1), jpeg(1, 1)};
    parts[4].imageData.resize(8);
    parts[5].imageData.resize(3);
    for(const ContentPart &part:parts)
    {
        std::string error;
        EXPECT_FALSE(checkImageParts({message({part})}, error));
        EXPECT_EQ(error, "Image #1 has invalid PNG/JPEG image metadata (missing or invalid dimensions)");
    }
}

#else

TEST(ImagePartsTest, ImageMetadataRequiresLlamaBuild)
{
    std::string error;
    EXPECT_FALSE(checkImageParts({message({png(1, 1)})}, error));
    EXPECT_EQ(error, "Image #1 metadata validation requires llama support");
}

#endif

} // namespace
} // namespace arbiterAI
