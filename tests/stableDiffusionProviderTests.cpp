/**
 * @file stableDiffusionProviderTests.cpp
 * @brief Unit tests for the local stable-diffusion.cpp image provider.
 *
 * Only compiled when ARBITERAI_ENABLE_STABLE_DIFFUSION is on. The end-to-end
 * generation tests skip unless SD_MODEL_PATH points at a real model file (SD
 * weights + inference are heavy), so the suite stays green without weights.
 */

#include "arbiterAI/providers/stableDiffusion.h"
#include "arbiterAI/modelManager.h"

#include <gtest/gtest.h>
#include <spdlog/sinks/ringbuffer_sink.h>
#include <spdlog/spdlog.h>
#include <zlib.h>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace arbiterAI
{

namespace
{

class LogCapture {
public:
    LogCapture():m_sink(std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(100))
    {
        m_sink->set_pattern("%v");
        spdlog::default_logger()->sinks().push_back(m_sink);
    }
    ~LogCapture()
    {
        std::vector<spdlog::sink_ptr> &sinks=spdlog::default_logger()->sinks();
        sinks.erase(std::remove(sinks.begin(), sinks.end(), m_sink), sinks.end());
    }
    std::string text() const
    {
        std::string all;
        for(const std::string &line:m_sink->last_formatted())
            all+=line;
        return all;
    }

private:
    std::shared_ptr<spdlog::sinks::ringbuffer_sink_mt> m_sink;
};

std::vector<uint8_t> base64Decode(const std::string &in)
{
    static const std::string tbl="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<uint8_t> out;
    uint32_t acc=0;
    int bits=0;
    for(char c:in)
    {
        size_t v=tbl.find(c);
        if(v==std::string::npos)
            break;
        acc=(acc<<6)|static_cast<uint32_t>(v);
        bits+=6;
        if(bits>=8)
        {
            bits-=8;
            out.push_back(static_cast<uint8_t>((acc>>bits)&0xFF));
        }
    }
    return out;
}

uint32_t readBE32(const std::vector<uint8_t> &b, size_t pos)
{
    return (uint32_t(b[pos])<<24)|(uint32_t(b[pos+1])<<16)|(uint32_t(b[pos+2])<<8)|uint32_t(b[pos+3]);
}

/// Decode the provider's PNG (8-bit, filter 0 rows) into raw pixel bytes; empty on failure.
std::vector<uint8_t> decodePngPixels(const std::vector<uint8_t> &png, uint32_t &width, uint32_t &height)
{
    std::vector<uint8_t> idat;
    uint32_t channels=0;
    for(size_t pos=8; pos+8<=png.size();)
    {
        uint32_t len=readBE32(png, pos);
        std::string type(png.begin()+pos+4, png.begin()+pos+8);
        if(pos+12+len>png.size())
            return {};
        if(type=="IHDR")
        {
            width=readBE32(png, pos+8);
            height=readBE32(png, pos+12);
            channels=png[pos+17]==6 ? 4 : 3;
        }
        else if(type=="IDAT")
            idat.insert(idat.end(), png.begin()+pos+8, png.begin()+pos+8+len);
        pos+=12+len;
    }

    const size_t rowBytes=static_cast<size_t>(width)*channels;
    std::vector<uint8_t> raw((rowBytes+1)*height);
    uLongf rawSize=static_cast<uLongf>(raw.size());
    if(channels==0 || uncompress(raw.data(), &rawSize, idat.data(), static_cast<uLong>(idat.size()))!=Z_OK || rawSize!=raw.size())
        return {};

    std::vector<uint8_t> pixels;
    for(uint32_t y=0; y<height; ++y)
        pixels.insert(pixels.end(), raw.begin()+y*(rowBytes+1)+1, raw.begin()+(y+1)*(rowBytes+1));
    return pixels;
}

} // namespace

class StableDiffusionProviderTest : public ::testing::Test
{
protected:
    StableDiffusion provider;
    ModelInfo model;

    void SetUp() override
    {
        model.model="sd-local";
        model.provider="stable-diffusion";
        model.mode=modes::Image;
        const char *path=std::getenv("SD_MODEL_PATH");
        if(path)
            model.filePath=std::string(path);
    }
};

// stable-diffusion is image-only: text methods must report NotImplemented.
TEST_F(StableDiffusionProviderTest, TextMethodsNotImplemented)
{
    CompletionRequest creq;
    CompletionResponse cresp;
    EXPECT_EQ(provider.completion(creq, model, cresp), ErrorCode::NotImplemented);

    EmbeddingRequest ereq;
    EmbeddingResponse eresp;
    EXPECT_EQ(provider.getEmbeddings(ereq, eresp), ErrorCode::NotImplemented);
}

// No model file configured → ModelNotFound before any generation work.
TEST_F(StableDiffusionProviderTest, MissingModelPathReported)
{
    ModelInfo noPath;
    noPath.model="sd-nopath";
    noPath.provider="stable-diffusion";
    noPath.mode=modes::Image;

    ImageGenerationRequest req;
    req.model="sd-nopath";
    req.prompt="a red cube";

    ImageGenerationResponse resp;
    EXPECT_EQ(provider.generateImage(req, noPath, resp), ErrorCode::ModelNotFound);
}

TEST_F(StableDiffusionProviderTest, InvalidSamplerRejected)
{
    model.filePath="/nonexistent.gguf";
    ImageGenerationRequest req;
    req.model=model.model;
    req.prompt="a red cube on a white background";
    req.size="256x256";
    req.steps=4;
    req.seed=42;

    for(const std::string &sampler:{"not_a_sampler", "bogus", "euler-a"})
    {
        SCOPED_TRACE(sampler);
        model.sdOptions={{"sampler", sampler}};
        LogCapture log;
        ImageGenerationResponse resp;
        EXPECT_EQ(provider.generateImage(req, model, resp), ErrorCode::InvalidRequest);
        EXPECT_NE(log.text().find(sampler), std::string::npos) << log.text();
        EXPECT_TRUE(resp.images.empty());
    }
}

TEST_F(StableDiffusionProviderTest, SamplerChangesImage)
{
    if(!model.filePath.has_value() || !std::filesystem::exists(model.filePath.value()))
        GTEST_SKIP() << "SD_MODEL_PATH not set or file missing";

    ImageGenerationRequest req;
    req.model=model.model;
    req.prompt="a red cube on a white background";
    req.size="256x256";
    req.steps=4;
    req.seed=42;

    std::vector<std::vector<uint8_t>> images;
    // The final three requests exercise absent, empty and explicit automatic selection.
    for(const std::string &sampler:{"euler", "euler_a", "euler_a", "<absent>", "", "auto"})
    {
        SCOPED_TRACE(sampler);
        model.sdOptions=nlohmann::json::object();
        if(sampler!="<absent>")
            model.sdOptions["sampler"]=sampler;
        ImageGenerationResponse resp;
        ASSERT_EQ(provider.generateImage(req, model, resp), ErrorCode::Success);
        ASSERT_EQ(resp.images.size(), 1u);
        uint32_t width=0, height=0;
        std::vector<uint8_t> pixels=decodePngPixels(base64Decode(resp.images[0].b64Json), width, height);
        ASSERT_FALSE(pixels.empty());
        ASSERT_EQ(width, 256u);
        ASSERT_EQ(height, 256u);
        images.push_back(std::move(pixels));
    }

    EXPECT_TRUE(images[0]!=images[1]) << "euler and euler_a produced identical pixels";
    EXPECT_TRUE(images[1]==images[2]) << "fixed-seed euler_a runs produced different pixels";
    EXPECT_TRUE(images[3]==images[4]) << "absent and empty sampler produced different pixels";
    EXPECT_TRUE(images[3]==images[5]) << "absent and auto sampler produced different pixels";
}

// End-to-end generation with a real model.
TEST_F(StableDiffusionProviderTest, GenerateProducesPng)
{
    if(!model.filePath.has_value() || !std::filesystem::exists(model.filePath.value()))
        GTEST_SKIP() << "SD_MODEL_PATH not set or file missing";

    ImageGenerationRequest req;
    req.model=model.model;
    req.prompt="a red cube on a white background";
    req.size="256x256";
    req.steps=4;

    ImageGenerationResponse resp;
    ErrorCode err=provider.generateImage(req, model, resp);
    EXPECT_EQ(err, ErrorCode::Success);
    ASSERT_FALSE(resp.images.empty());
    // base64 PNG starts with iVBORw0KGgo (the PNG signature encoded).
    EXPECT_EQ(resp.images[0].b64Json.rfind("iVBORw0KGgo", 0), 0u);
    EXPECT_EQ(resp.provider, "stable-diffusion");

    // A picture, not a blank frame: a mismatched ggml tends to decode to one colour.
    uint32_t width=0, height=0;
    std::vector<uint8_t> pixels=decodePngPixels(base64Decode(resp.images[0].b64Json), width, height);
    ASSERT_FALSE(pixels.empty());
    EXPECT_EQ(width, 256u);
    EXPECT_EQ(height, 256u);
    auto [lo, hi]=std::minmax_element(pixels.begin(), pixels.end());
    EXPECT_GT(*hi-*lo, 64) << "pixel range " << int(*lo) << ".." << int(*hi);
}

} // namespace arbiterAI
