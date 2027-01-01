#include "arbiterAI/providers/vibevoice.h"

#include <iostream>
#include <string>

#ifndef ARBITERAI_ENABLE_VIBEVOICE
#error "The consumer requires an ArbiterAI build with VibeVoice enabled"
#endif

namespace
{

bool expectError(const char *operation, arbiterAI::ErrorCode actual,
    arbiterAI::ErrorCode expected, const char *expectedName)
{
    if(actual==expected)
        return true;
    std::cerr << operation << ": expected " << expectedName
              << " (" << static_cast<int>(expected) << "), got "
              << static_cast<int>(actual) << '\n';
    return false;
}

bool textMethodsNotImplemented()
{
    arbiterAI::VibeVoice provider;
    arbiterAI::ModelInfo model;
    arbiterAI::CompletionRequest request;
    arbiterAI::CompletionResponse response;
    arbiterAI::EmbeddingRequest embeddingRequest;
    arbiterAI::EmbeddingResponse embeddingResponse;
    bool completion=expectError("completion", provider.completion(request, model, response),
        arbiterAI::ErrorCode::NotImplemented, "NotImplemented");
    bool embedding=expectError("getEmbeddings",
        provider.getEmbeddings(embeddingRequest, embeddingResponse),
        arbiterAI::ErrorCode::NotImplemented, "NotImplemented");
    return completion && embedding;
}

bool missingModelPathReported()
{
    arbiterAI::VibeVoice provider;
    arbiterAI::ModelInfo model;
    model.model="vibevoice-nopath";
    model.provider="vibevoice";
    model.mode=arbiterAI::modes::Speech;
    arbiterAI::SpeechRequest request;
    request.model=model.model;
    request.input="hello world";
    arbiterAI::SpeechResponse response;
    return expectError("synthesizeSpeech", provider.synthesizeSpeech(request, model, response),
        arbiterAI::ErrorCode::ModelNotFound, "ModelNotFound");
}

}

int main(int argc, char **argv)
{
    if(argc > 2)
    {
        std::cerr << "Usage: vibevoice_consumer [TextMethodsNotImplemented|MissingModelPathReported]\n";
        return 2;
    }
    std::string selected=argc==2 ? argv[1] : "";
    if(!selected.empty() && selected!="TextMethodsNotImplemented"
        && selected!="MissingModelPathReported")
    {
        std::cerr << "Unknown check: " << selected << '\n';
        return 2;
    }
    bool passed=true;
    if(selected.empty() || selected=="TextMethodsNotImplemented")
    {
        bool result=textMethodsNotImplemented();
        std::cout << "TextMethodsNotImplemented: " << (result ? "PASS" : "FAIL") << '\n';
        passed=result && passed;
    }
    if(selected.empty() || selected=="MissingModelPathReported")
    {
        bool result=missingModelPathReported();
        std::cout << "MissingModelPathReported: " << (result ? "PASS" : "FAIL") << '\n';
        passed=result && passed;
    }
    return passed ? 0 : 1;
}
