#ifndef _ARBITERAI_LOOMEMBEDDINGQUALIFICATION_H_
#define _ARBITERAI_LOOMEMBEDDINGQUALIFICATION_H_

#include <arbiterAI/arbiterAI.h>
#include <arbiterAI/modelManager.h>
#include <arbiterAI/telemetryCollector.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace arbiterAI
{
namespace test
{
inline void embeddingRequire(bool condition, const std::string &message)
{
    if(!condition) throw std::runtime_error(message);
}

// Shared by the opt-in native test and the separately installed C++17 consumer.
// The caller installs syscall isolation before constructing the facade.
inline void qualifyLoomEmbeddings(ArbiterAI &ai, const std::filesystem::path &package,
    const std::filesystem::path &nativeReference, const std::filesystem::path &publisherReference)
{
    std::ifstream nativeFile(nativeReference);
    const nlohmann::json native=nlohmann::json::parse(nativeFile);
    std::ifstream referenceFile(publisherReference);
    const nlohmann::json reference=nlohmann::json::parse(referenceFile);
    std::ifstream publisherFile(publisherReference.parent_path() /
        reference.at("reference").at("file").get<std::string>(), std::ios::binary);
    std::vector<float> publisher(3 * 1024);
    publisherFile.read(reinterpret_cast<char *>(publisher.data()), publisher.size() * sizeof(float));
    embeddingRequire(publisherFile.gcount() == 3 * 4096, "missing publisher F32 reference");
    std::vector<std::string> inputs;
    for(const nlohmann::json &row:reference.at("cases")) inputs.push_back(row.at("text"));
    embeddingRequire(inputs.size() == 3 && native.at("data").size() == 3, "expected three reference rows");
    ModelInfo model;
    model.model="loom-embedding-qualification";
    model.provider="loom";
    model.mode="embedding";
    LoomOptions options;
    options.packagePath=std::filesystem::absolute(package).string();
    options.cardPath="model.json";
    options.service="embed";
    options.preset="embedding";
    options.variant="bfp16ebs8";
    options.programs="source";
    options.device="xdna://0?columns=8";
    options.bounds={128, 1, 1, 1, 4, 2048, 2048};
    model.loomOptions=options;
    std::string error;
    embeddingRequire(ModelManager::instance().addModelFromJson(
        ModelManager::modelInfoToJson(model), error), error);
    auto invoke=[&](const EmbeddingRequest &request, ErrorCode expected=ErrorCode::Success)
    {
        EmbeddingResponse response{};
        const ErrorCode code=ai.getEmbeddings(request, response);
        embeddingRequire(code == expected, "embedding facade code: expected " +
            std::to_string(static_cast<int>(expected)) + ", got " + std::to_string(static_cast<int>(code)));
        if(expected != ErrorCode::Success)
        {
            embeddingRequire(response.data.empty() && response.usage.total_tokens == -1,
                "rejected embedding published data/usage");
        }
        return response;
    };
    EmbeddingRequest request;
    request.model=model.model;
    request.input=inputs;
    for(int cycle=0; cycle < 2; ++cycle)
    {
        request.input=inputs;
        request.dimensions.reset();
        const EmbeddingResponse full=invoke(request);
        embeddingRequire(full.model == model.model && full.data.size() == 3 &&
            full.usage.prompt_tokens == 23 && full.usage.total_tokens == 23 &&
            full.usage.completion_tokens == 0, "reference row count/model/23-token usage mismatch");
        for(size_t row=0; row < 3; ++row)
        {
            embeddingRequire(full.data[row].index == static_cast<int>(row) &&
                full.data[row].embedding.size() == 1024, "reference index/dimensions mismatch");
            double norm=0, dot=0, targetNorm=0, maximum=0;
            const std::vector<float> target=native.at("data").at(row).at("embedding");
            embeddingRequire(target.size() == 1024, "native reference dimensions mismatch");
            for(size_t column=0; column < 1024; ++column)
            {
                const double value=full.data[row].embedding[column];
                const double independent=publisher[row * 1024 + column];
                norm+=value * value;
                dot+=value * independent;
                targetNorm+=independent * independent;
                maximum=std::max(maximum, std::abs(value - target[column]));
            }
            const double cosine=dot / std::sqrt(norm * targetNorm);
            embeddingRequire(std::isfinite(cosine) && cosine >= reference.at("acceptance").at("minimum_cosine").get<double>() &&
                std::abs(std::sqrt(norm) - 1.0) <= 2e-6 && maximum <= 2e-6,
                "publisher/native reference mismatch at row " + std::to_string(row) + ": cosine=" +
                    std::to_string(cosine) + ", maximum error=" + std::to_string(maximum));
            std::cout<<"NPU row "<<row<<" publisher cosine="<<cosine<<" native max error="<<maximum<<'\n';
        }
        for(int dimensions:{1, 64, 256, 1024})
        {
            request.input=std::vector<std::string>{inputs[2], inputs[0]};
            request.dimensions=dimensions;
            const EmbeddingResponse shortened=invoke(request);
            embeddingRequire(shortened.data.size() == 2 && shortened.usage.total_tokens == 15,
                "permuted prefix row count/token usage mismatch");
            for(size_t row=0; row < 2; ++row)
            {
                const size_t source=row == 0 ? 2 : 0;
                double norm=0;
                for(int column=0; column < dimensions; ++column)
                    norm+=static_cast<double>(full.data[source].embedding[column]) * full.data[source].embedding[column];
                embeddingRequire(shortened.data[row].index == static_cast<int>(row) &&
                    shortened.data[row].embedding.size() == static_cast<size_t>(dimensions), "prefix index/size mismatch");
                for(int column=0; column < dimensions; ++column)
                    embeddingRequire(std::abs(shortened.data[row].embedding[column] -
                        full.data[source].embedding[column] / std::sqrt(norm)) <= 2e-6,
                        "permuted prefix mismatch at " + std::to_string(dimensions) + " dimensions");
            }
        }
        request.input=inputs[1];
        request.dimensions=1024;
        const EmbeddingResponse single=invoke(request);
        embeddingRequire(single.data[0].embedding == full.data[1].embedding && single.usage.total_tokens == 8,
            "single-string embedding differs from its batched row");
        // Every short sequence occupies eight slots: sixteen exactly fill128.
        request.dimensions=1;
        request.input=std::vector<std::string>(16, "x");
        const EmbeddingResponse boundary=invoke(request);
        embeddingRequire(boundary.data.size() == 16 && boundary.usage.total_tokens == 32,
            "sixteen short sequences should exactly fill128 aligned slots (32 actual tokens)");
        for(size_t row=0; row < 16; ++row)
            embeddingRequire(boundary.data[row].index == static_cast<int>(row) &&
                boundary.data[row].embedding == boundary.data[0].embedding, "cohort sequence isolation/order mismatch");
        request.input=std::vector<std::string>(17, "x");
        invoke(request, ErrorCode::InvalidRequest);
        // The128-token boundary includes the publisher EOS token.
        std::string boundaryText="x";
        for(int repeat=1; repeat < 127; ++repeat) boundaryText+=" x";
        request.input=boundaryText;
        embeddingRequire(invoke(request).usage.total_tokens == 128,
            "single sequence should exactly fill128 tokens including EOS");
        request.input=boundaryText + " x";
        invoke(request, ErrorCode::InvalidRequest);
        // Nine-token rows consume sixteen slots each: nine rows use144 even
        // though their81 actual tokens fit128. No implicit split/truncation.
        request.input=std::vector<std::string>(9, inputs[0]);
        invoke(request, ErrorCode::InvalidRequest);
        // Input-policy errors must leave the resident package usable.
        request.input=inputs;
        request.dimensions=1024;
        embeddingRequire(invoke(request).data[0].embedding == full.data[0].embedding,
            "valid replay after cohort rejection changed output");
        embeddingRequire(ai.getLoadedModels().size() == 1, "missing actual NPU residency report");
        embeddingRequire(ai.unloadModel(model.model) == ErrorCode::Success && ai.getLoadedModels().empty(),
            "NPU resources/report did not retire");
    }
    model.loomOptions->device="xdna://999?columns=8";
    embeddingRequire(ModelManager::instance().updateModelFromJson(
        ModelManager::modelInfoToJson(model), error), error);
    invoke(request, ErrorCode::InvalidRequest);
    embeddingRequire(ai.getLoadedModels().empty(), "unavailable NPU left a resident package report");
    std::cout<<"Native facade NPU embeddings: two residencies; full/prefix/order/publisher/cohort/rejection/replay/device error passed\n";
}
}
}
#endif
