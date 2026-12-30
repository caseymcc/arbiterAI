#ifndef _ARBITERAI_LOOMIMAGEQUALIFICATION_H_
#define _ARBITERAI_LOOMIMAGEQUALIFICATION_H_

#include <arbiterAI/arbiterAI.h>
#include <arbiterAI/modelManager.h>
#include <arbiterAI/providers/loom.h>
#include <arbiterAI/telemetryCollector.h>
#include <openssl/sha.h>
#include <zlib.h>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace arbiterAI
{
namespace test
{
inline void imageRequire(bool condition, const std::string &message)
{
    if(!condition) throw std::runtime_error(message);
}

// Independent decoder for the upstream encoder's RGBA8/filter-zero PNG
// contract. Verify checksums and exact inflated extent before hashing RGB.
inline std::string imageRgbHash(const std::vector<uint8_t> &png, uint32_t extent)
{
    const uint8_t signature[]={137,80,78,71,13,10,26,10};
    imageRequire(png.size() > 33 && std::equal(signature, signature+8, png.begin()), "invalid PNG signature");
    auto integer=[&](size_t offset)
    {
        imageRequire(offset + 4 <= png.size(), "truncated PNG integer");
        uint32_t value=0;
        for(size_t i=0; i < 4; ++i) value=(value << 8) | png[offset+i];
        return value;
    };
    std::vector<uint8_t> compressed;
    bool header=false, end=false;
    size_t offset=8;
    while(offset < png.size())
    {
        imageRequire(png.size()-offset >= 12, "truncated PNG chunk");
        const uint32_t length=integer(offset);
        imageRequire(length <= png.size()-offset-12, "PNG chunk length overflow");
        const std::string tag(png.begin()+offset+4, png.begin()+offset+8);
        const uLong crc=crc32(0, png.data()+offset+4, length+4);
        imageRequire(crc == integer(offset+8+length), "PNG CRC mismatch");
        if(tag == "IHDR")
        {
            imageRequire(!header && offset == 8 && length == 13 &&
                integer(offset+8) == extent && integer(offset+12) == extent &&
                png[offset+16] == 8 && png[offset+17] == 6 && png[offset+18] == 0 &&
                png[offset+19] == 0 && png[offset+20] == 0, "PNG geometry/RGBA8 contract mismatch");
            header=true;
        }
        else if(tag == "IDAT")
        {
            imageRequire(header && !end, "PNG data out of order");
            compressed.insert(compressed.end(), png.begin()+offset+8, png.begin()+offset+8+length);
        }
        else if(tag == "IEND")
        {
            imageRequire(header && !compressed.empty() && !end && length == 0 &&
                offset+12 == png.size(), "PNG end mismatch");
            end=true;
        }
        else imageRequire(false, "unexpected native PNG chunk");
        offset+=12+length;
    }
    imageRequire(end, "missing PNG end");
    std::vector<uint8_t> decoded(static_cast<size_t>(extent) * (4*extent+1));
    uLongf size=decoded.size();
    imageRequire(uncompress(decoded.data(), &size, compressed.data(), compressed.size()) == Z_OK &&
        size == decoded.size(), "PNG DEFLATE/Adler/decoded extent mismatch");
    std::vector<uint8_t> rgb;
    rgb.reserve(static_cast<size_t>(extent)*extent*3);
    for(size_t y=0; y < extent; ++y)
    {
        const size_t row=y*(4*extent+1);
        imageRequire(decoded[row] == 0, "native PNG filter must be zero");
        for(size_t x=0; x < extent; ++x)
        {
            const size_t pixel=row+1+4*x;
            imageRequire(decoded[pixel+3] == 255, "native image is not opaque");
            rgb.insert(rgb.end(), decoded.begin()+pixel, decoded.begin()+pixel+3);
        }
    }
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(rgb.data(), rgb.size(), digest);
    std::ostringstream hex;
    for(unsigned char byte:digest) hex<<std::hex<<std::setw(2)<<std::setfill('0')<<static_cast<unsigned>(byte);
    return hex.str();
}

inline void qualifyLoomImage(ArbiterAI &ai, const std::filesystem::path &package,
    const std::filesystem::path &referencePath)
{
    std::ifstream referenceFile(referencePath);
    const nlohmann::json reference=nlohmann::json::parse(referenceFile);
    ModelInfo model;
    model.model="loom-image-qualification"; model.provider="loom"; model.mode="image";
    LoomOptions options;
    options.packagePath=std::filesystem::absolute(package).string();
    options.cardPath="model.json"; options.service="image"; options.preset="image-bounded-workspace";
    options.variant="int8-convrot"; options.programs="source"; options.device="amdgpu://0";
    options.bounds={512, 1, 1, 1, 4, 16, 28672};
    model.loomOptions=options;
    std::string error;
    imageRequire(ModelManager::instance().addModelFromJson(ModelManager::modelInfoToJson(model), error), error);
    ImageGenerationRequest request;
    request.model=model.model; request.prompt=reference.at("short_prompt");
    request.seed=0; request.steps=8; request.n=1; request.size="384x384";
    std::string first;
    auto compare=[&](const std::string &name, uint32_t extent, const std::string &expected)
    {
        ImageGenerationResponse response;
        const ErrorCode code=ai.generateImage(request, response);
        const std::shared_ptr<Loom> provider=std::dynamic_pointer_cast<Loom>(ai.getSharedProvider("loom"));
        imageRequire(code == ErrorCode::Success, name + ": native image facade returned " +
            std::to_string(static_cast<int>(code)) + ": " +
            (provider ? provider->lastErrorDetail() : "Loom provider unavailable"));
        imageRequire(response.images.size() == 1 && response.model == model.model && response.provider == "loom",
            "image count/identity mismatch");
        const GeneratedImage &image=response.images[0];
        std::string encoded=image.b64Json;
        if(request.responseFormat == std::optional<std::string>{"url"})
        {
            imageRequire(encoded.empty() && image.url.rfind("data:image/png;base64,", 0) == 0, "expected PNG data URL only");
            encoded=image.url.substr(22);
        }
        else imageRequire(image.url.empty(), "expected base64 only");
        std::vector<uint8_t> png;
        imageRequire(base64Decode(encoded, png), "invalid image base64");
        const std::string actual=imageRgbHash(png, extent);
        if(const char *directory=std::getenv("ARBITERAI_LOOM_IMAGE_OUTPUT"))
        {
            std::filesystem::create_directories(directory);
            std::ofstream output(std::filesystem::path(directory)/(name+".png"), std::ios::binary);
            output.write(reinterpret_cast<const char *>(png.data()), png.size());
            imageRequire(output.good(), "failed saving PNG evidence");
        }
        imageRequire(expected.empty() || actual == expected, name + ": RGB reference expected " + expected + ", got " + actual);
        std::cout<<"image "<<name<<" "<<extent<<"x"<<extent<<" rgb_sha256="<<actual<<std::endl;
        return actual;
    };
    const auto hashes=reference.at("rgb_sha256").at("int8-convrot");
    for(int cycle=0; cycle < 2; ++cycle)
    {
        request.prompt=reference.at("short_prompt"); request.size="384x384"; request.seed=0; request.responseFormat.reset();
        const std::string actual=compare("reference384-cycle"+std::to_string(cycle), 384, hashes.at("384x384"));
        if(cycle == 0) first=actual;
        imageRequire(actual == first, "reloaded package changed seeded RGB");
        if(cycle == 0)
        {
            request.responseFormat="url";
            compare("data-url", 384, first);
            request.responseFormat.reset(); request.seed=1;
            imageRequire(compare("changed-seed", 384, "") != first, "changed seed reused pixels");
            request.seed=0; request.size.reset();
            compare("reference1024-default", 1024, hashes.at("1024x1024"));
            request.prompt=reference.at("long_prompt"); request.size="1024x1024";
            compare("reference1024-long", 1024, hashes.at("1024x1024-long"));
            request.prompt="a blue boat on a sunny lake"; request.size="384x384";
            imageRequire(compare("changed-prompt", 384, "") != first, "changed prompt reused pixels");
            const auto valid=request;
            for(const std::string field:{"steps", "size", "seed", "n", "format", "negative"})
            {
                request=valid;
                if(field == "steps") request.steps=9;
                if(field == "size") request.size="512x512";
                if(field == "seed") request.seed=-1;
                if(field == "n") request.n=2;
                if(field == "format") request.responseFormat="jpeg";
                if(field == "negative") request.negativePrompt="bad";
                ImageGenerationResponse rejected;
                imageRequire(ai.generateImage(request, rejected) == ErrorCode::InvalidRequest && rejected.images.empty(),
                    "unsupported "+field+" accepted or published an image");
            }
            request=valid; request.prompt=reference.at("short_prompt"); request.seed=0;
            compare("recovered", 384, first);
        }
        imageRequire(ai.getLoadedModels().size() == 1 && ai.getLoadedModels()[0].provider == "loom",
            "missing native image residency report");
        imageRequire(ai.unloadModel(model.model) == ErrorCode::Success && ai.getLoadedModels().empty(),
            "native image retirement/report release failed");
    }
    model.loomOptions->device="amdgpu://999999";
    imageRequire(ModelManager::instance().updateModelFromJson(ModelManager::modelInfoToJson(model), error), error);
    ImageGenerationResponse rejected;
    imageRequire(ai.generateImage(request, rejected) != ErrorCode::Success && rejected.images.empty() &&
        ai.getLoadedModels().empty(), "unavailable image device published output/residency");
    model.loomOptions=options;
    imageRequire(ModelManager::instance().updateModelFromJson(ModelManager::modelInfoToJson(model), error), error);
    compare("device-recovered", 384, first);
    imageRequire(ai.unloadModel(model.model) == ErrorCode::Success && ai.getLoadedModels().empty(), "recovery unload failed");
}
}
}
#endif
