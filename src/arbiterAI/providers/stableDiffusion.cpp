#include "arbiterAI/providers/stableDiffusion.h"

#include <stable-diffusion.h>
#include <zlib.h>

#include <spdlog/spdlog.h>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace arbiterAI
{

namespace
{

/// Standard base64 alphabet encoder.
std::string base64Encode(const uint8_t *data, size_t len)
{
    static const char *tbl="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len+2)/3)*4);
    size_t i=0;
    for(; i+3<=len; i+=3)
    {
        uint32_t n=(data[i]<<16)|(data[i+1]<<8)|data[i+2];
        out.push_back(tbl[(n>>18)&0x3F]);
        out.push_back(tbl[(n>>12)&0x3F]);
        out.push_back(tbl[(n>>6)&0x3F]);
        out.push_back(tbl[n&0x3F]);
    }
    if(i<len)
    {
        uint32_t n=data[i]<<16;
        bool two=(i+1<len);
        if(two) n|=data[i+1]<<8;
        out.push_back(tbl[(n>>18)&0x3F]);
        out.push_back(tbl[(n>>12)&0x3F]);
        out.push_back(two?tbl[(n>>6)&0x3F]:'=');
        out.push_back('=');
    }
    return out;
}

void appendBE32(std::vector<uint8_t> &v, uint32_t x)
{
    v.push_back(static_cast<uint8_t>((x>>24)&0xFF));
    v.push_back(static_cast<uint8_t>((x>>16)&0xFF));
    v.push_back(static_cast<uint8_t>((x>>8)&0xFF));
    v.push_back(static_cast<uint8_t>(x&0xFF));
}

/// Append a PNG chunk (length, type, data, CRC-32 over type+data).
void appendChunk(std::vector<uint8_t> &png, const char *type, const std::vector<uint8_t> &data)
{
    appendBE32(png, static_cast<uint32_t>(data.size()));
    size_t crcStart=png.size();
    png.insert(png.end(), type, type+4);
    png.insert(png.end(), data.begin(), data.end());
    uLong crc=crc32(0L, Z_NULL, 0);
    crc=crc32(crc, png.data()+crcStart, static_cast<uInt>(png.size()-crcStart));
    appendBE32(png, static_cast<uint32_t>(crc));
}

/// Encode raw 8-bit RGB(A) pixels as a PNG (deflate via zlib). Returns empty on failure.
std::vector<uint8_t> encodePng(uint32_t width, uint32_t height, uint32_t channels, const uint8_t *pixels)
{
    if(channels!=3 && channels!=4)
        return {};

    // Filter each scanline with filter type 0 (None): [0][row bytes].
    const size_t rowBytes=static_cast<size_t>(width)*channels;
    std::vector<uint8_t> raw;
    raw.reserve((rowBytes+1)*height);
    for(uint32_t y=0; y<height; ++y)
    {
        raw.push_back(0);
        raw.insert(raw.end(), pixels+y*rowBytes, pixels+(y+1)*rowBytes);
    }

    uLongf compBound=compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> comp(compBound);
    if(compress2(comp.data(), &compBound, raw.data(), static_cast<uLong>(raw.size()), Z_BEST_SPEED)!=Z_OK)
        return {};
    comp.resize(compBound);

    std::vector<uint8_t> png={0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};

    std::vector<uint8_t> ihdr;
    appendBE32(ihdr, width);
    appendBE32(ihdr, height);
    ihdr.push_back(8);                        // bit depth
    ihdr.push_back(channels==4?6:2);          // color type: 2=RGB, 6=RGBA
    ihdr.push_back(0);                        // compression
    ihdr.push_back(0);                        // filter
    ihdr.push_back(0);                        // interlace
    appendChunk(png, "IHDR", ihdr);
    appendChunk(png, "IDAT", comp);
    appendChunk(png, "IEND", {});

    return png;
}

} // namespace

StableDiffusion::StableDiffusion()
    : BaseProvider("stable-diffusion")
{
}

StableDiffusion::~StableDiffusion()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    for(auto &entry:m_contexts)
    {
        if(entry.second)
            sd_ctx_free(entry.second);

        auto nameIt=m_contextModelNames.find(entry.first);
        if(nameIt!=m_contextModelNames.end())
            notifyModelReleased(nameIt->second);
    }
    m_contexts.clear();
    m_contextModelNames.clear();
}

ErrorCode StableDiffusion::completion(const CompletionRequest &request,
    const ModelInfo &model,
    CompletionResponse &response)
{
    return ErrorCode::NotImplemented;
}

ErrorCode StableDiffusion::streamingCompletion(const CompletionRequest &request,
    std::function<void(const std::string &)> callback)
{
    return ErrorCode::NotImplemented;
}

ErrorCode StableDiffusion::getEmbeddings(const EmbeddingRequest &request,
    EmbeddingResponse &response)
{
    return ErrorCode::NotImplemented;
}

std::string StableDiffusion::resolveModelPath(const ModelInfo &model)
{
    return resolveDownloadableModelFile(model);
}

sd_ctx_t *StableDiffusion::acquireContext(const std::string &modelPath, const std::string &vaePath,
    const std::string &modelName)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    const ContextKey key{modelPath, vaePath};
    auto it=m_contexts.find(key);
    if(it!=m_contexts.end())
        return it->second;

    // Context creation is lazy: the model is read on the first generation.
    sd_ctx_opt_t *params=sd_ctx_opt_create();
    sd_ctx_t *ctx=nullptr;
    if(!params
        || sd_opt_set_string(params, "model_path", modelPath.c_str())!=SD_STATUS_OK
        || (!vaePath.empty() && sd_opt_set_string(params, "vae_path", vaePath.c_str())!=SD_STATUS_OK)
        || sd_ctx_create(params, &ctx)!=SD_STATUS_OK)
    {
        spdlog::warn("StableDiffusion provider: failed to create a context for '{}': {}", modelPath, sd_get_last_error());
        sd_opt_free(params);
        return nullptr;
    }
    sd_opt_free(params);

    m_contexts.emplace(key, ctx);
    m_contextModelNames.emplace(key, modelName);
    notifyModelLoaded(modelName);
    return ctx;
}

ErrorCode StableDiffusion::generateImage(const ImageGenerationRequest &request,
    const ModelInfo &model,
    ImageGenerationResponse &response)
{
    std::string modelPath=resolveModelPath(model);
    if(modelPath.empty())
    {
        spdlog::warn("StableDiffusion provider: no model file configured for '{}'", model.model);
        return ErrorCode::ModelNotFound;
    }

    // Defaults from the model's sd_options; request fields override.
    bool haveOpts=model.sdOptions.is_object();
    int width=haveOpts ? model.sdOptions.value("width", 512) : 512;
    int height=haveOpts ? model.sdOptions.value("height", 512) : 512;
    int defaultSteps=haveOpts ? model.sdOptions.value("steps", 0) : 0;
    std::string sampler=haveOpts ? model.sdOptions.value("sampler", std::string{}) : std::string{};
    std::filesystem::path vaePath=haveOpts ? model.sdOptions.value("vae_path", std::string{}) : std::string{};
    if(!vaePath.empty())
    {
        if(vaePath.is_relative())
            vaePath=std::filesystem::path(modelPath).parent_path()/vaePath;
        std::error_code error;
        if(!std::filesystem::exists(vaePath, error))
        {
            spdlog::warn("StableDiffusion provider: VAE file not found: '{}'", vaePath.string());
            return ErrorCode::ModelLoadError;
        }
    }

    // Parse "WIDTHxHEIGHT" if provided (OpenAI-style "size") — overrides the default.
    if(request.size.has_value())
    {
        int w=0, h=0;
        if(std::sscanf(request.size->c_str(), "%dx%d", &w, &h)==2 && w>0 && h>0)
        {
            width=w;
            height=h;
        }
    }

    sd_ctx_t *ctx=acquireContext(modelPath, vaePath.string(), model.model);
    if(!ctx)
        return ErrorCode::ModelLoadError;

    sd_img_gen_opt_t *gp=sd_img_gen_opt_create();
    std::string negative=request.negativePrompt.value_or("");
    int steps=request.steps.has_value() && request.steps.value()>0 ? request.steps.value() : defaultSteps;
    bool set=gp
        && sd_opt_set_string(gp, "prompt", request.prompt.c_str())==SD_STATUS_OK
        && sd_opt_set_string(gp, "negative_prompt", negative.c_str())==SD_STATUS_OK
        && sd_opt_set_int(gp, "width", width)==SD_STATUS_OK
        && sd_opt_set_int(gp, "height", height)==SD_STATUS_OK
        && sd_opt_set_int(gp, "batch_count", request.n.value_or(1))==SD_STATUS_OK
        && sd_opt_set_int(gp, "seed", request.seed.value_or(-1))==SD_STATUS_OK
        && (sampler.empty() || sd_opt_set_string(gp, "sample.method", sampler.c_str())==SD_STATUS_OK)
        && (steps<=0 || sd_opt_set_int(gp, "sample.steps", steps)==SD_STATUS_OK)
        && (!haveOpts || !model.sdOptions.contains("cfg_scale")
            || sd_opt_set_float(gp, "sample.guidance.txt_cfg", model.sdOptions.value("cfg_scale", 0.0))==SD_STATUS_OK);
    if(!set)
    {
        spdlog::warn("StableDiffusion provider: invalid generation options for '{}' (sampler='{}'): {}",
            model.model, sampler, sd_get_last_error());
        sd_opt_free(gp);
        return ErrorCode::InvalidRequest;
    }

    sd_result_t *result=nullptr;
    sd_status_t status;
    {
        // sd_generate_image is not reentrant on a shared context — serialize.
        std::lock_guard<std::mutex> lock(m_inferenceMutex);
        status=sd_generate_image(ctx, gp, &result);
    }
    sd_opt_free(gp);
    if(status!=SD_STATUS_OK)
    {
        spdlog::warn("StableDiffusion provider: sd_generate_image failed for '{}': {}", model.model, sd_get_last_error());
        return status==SD_STATUS_LOAD_FAILED ? ErrorCode::ModelLoadError : ErrorCode::GenerationError;
    }

    // Images are U8 tensors of shape [channels, width, height], channels interleaved.
    for(size_t i=0; i<sd_result_get_image_count(result); ++i)
    {
        const sd_tensor_t *img=sd_result_get_image(result, i);
        if(!img || sd_tensor_rank(img)!=3)
            continue;
        std::vector<uint8_t> png=encodePng(static_cast<uint32_t>(sd_tensor_dim(img, 1)),
            static_cast<uint32_t>(sd_tensor_dim(img, 2)),
            static_cast<uint32_t>(sd_tensor_dim(img, 0)),
            static_cast<const uint8_t *>(sd_tensor_data(img)));
        if(!png.empty())
        {
            GeneratedImage out;
            out.b64Json=base64Encode(png.data(), png.size());
            out.revisedPrompt=request.prompt;
            response.images.push_back(std::move(out));
        }
    }
    sd_result_free(result);

    if(response.images.empty())
        return ErrorCode::GenerationError;

    response.model=model.model;
    response.provider="stable-diffusion";

    return ErrorCode::Success;
}

} // namespace arbiterAI
