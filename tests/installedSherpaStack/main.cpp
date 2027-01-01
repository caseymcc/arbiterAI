#include <arbiterAI/arbiterAI.h>

#include <filesystem>
#include <fstream>
#include <iostream>

int main(int argc, char **argv)
{
    if(argc != 2 || !std::filesystem::is_directory(argv[1])
       || !std::filesystem::is_empty(argv[1]))
    {
        std::cerr << "Provide a new empty owned configuration directory\n";
        return 2;
    }
    const std::filesystem::path configRoot=argv[1];
    std::filesystem::create_directory(configRoot/"models");
    std::ofstream models(configRoot/"models"/"empty.json");
    models << R"({"models":[]})";
    models.close();
    if(!models)
    {
        std::cerr << "Cannot write owned model configuration\n";
        return 2;
    }
    arbiterAI::RemoteConfigOptions remote;
    remote.enabled=false;
    remote.localPath=configRoot/"disabled-cache";
    arbiterAI::ArbiterAI facade;
    if(facade.initialize({argv[1]}, remote) != arbiterAI::ErrorCode::Success)
    {
        std::cerr << "Facade initialization failed\n";
        return 1;
    }
    arbiterAI::AudioTranscriptionRequest request;
    request.model="stack-regression-absent-model";
    arbiterAI::AudioTranscriptionResponse response;
    if(facade.transcribe(request, response) != arbiterAI::ErrorCode::UnknownModel)
    {
        std::cerr << "Expected UnknownModel for the empty configuration\n";
        return 1;
    }
    std::cout << "Installed facade initialization/transcription passed (link fixture; no inference)\n";
    return 0;
}
