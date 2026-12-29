#include <arbiterAI.h>
#include <chatClient.h>
#include <modelManager.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace
{
bool readBytes(const std::string &path, std::vector<uint8_t> &bytes)
{
    std::ifstream file(path, std::ios::binary);
    if(!file)
        return false;
    bytes.assign(std::istreambuf_iterator<char>(file), {});
    return !file.bad() && !bytes.empty();
}

bool writeBytes(const std::string &path, const std::vector<uint8_t> &bytes)
{
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    return file.good();
}

arbiterAI::ErrorCode invoke(arbiterAI::ArbiterAI &ai, const std::string &action,
    const std::string &model, const std::string &path)
{
    using arbiterAI::ErrorCode;
    if(action == "text" || action == "stream" || action == "chat" || action == "vision")
    {
        arbiterAI::CompletionRequest request;
        request.model=model;
        request.temperature=0;
        request.enable_thinking=false;
        request.max_tokens=16;
        arbiterAI::Message message{};
        message.role="user";
        message.content="What is 2+2? Reply with only the number.";
        if(action == "stream")
            message.content="Reply with exactly the word COBALT.";
        if(action == "vision")
        {
            arbiterAI::ContentPart image;
            image.type="image";
            image.mimeType="image/png";
            if(!readBytes(path, image.imageData))
                return ErrorCode::InvalidRequest;
            arbiterAI::ContentPart question;
            question.type="text";
            question.text="What color fills this image? Reply with only the color name.";
            message.parts={image, question};
            message.content.clear();
        }
        request.messages={message};
        if(action == "stream")
        {
            const ErrorCode code=ai.streamingCompletion(request, [](const std::string &chunk)
            {
                std::cout<<chunk<<std::flush;
            });
            std::cout<<'\n';
            // Check the terminal code even when chunks were already printed.
            return code;
        }
        arbiterAI::CompletionResponse response{};
        ErrorCode code;
        if(action == "chat")
        {
            arbiterAI::ChatConfig config;
            config.model=model;
            config.enableCache=false;
            std::shared_ptr<arbiterAI::ChatClient> client=ai.createChatClient(config);
            if(!client)
                return ErrorCode::InvalidRequest;
            code=client->completion(request, response);
        }
        else
            code=ai.completion(request, response);
        if(code == ErrorCode::Success)
            std::cout<<response.text<<"\nfinish="<<response.finishReason
                <<" tokens="<<response.usage.total_tokens<<'\n';
        return code;
    }
    if(action == "embedding")
    {
        arbiterAI::EmbeddingRequest request;
        request.model=model;
        request.input=std::vector<std::string>{
            "The library is open on Saturday.", "Bonjour, le monde."};
        request.dimensions=256;
        arbiterAI::EmbeddingResponse response{};
        const ErrorCode code=ai.getEmbeddings(request, response);
        if(code == ErrorCode::Success)
            for(const arbiterAI::Embedding &row:response.data)
                std::cout<<"index="<<row.index<<" dimensions="<<row.embedding.size()<<'\n';
        return code;
    }
    if(action == "transcribe")
    {
        arbiterAI::AudioTranscriptionRequest request;
        request.model=model;
        request.filename=std::filesystem::path(path).filename().string();
        request.language="en";
        if(!readBytes(path, request.audio))
            return ErrorCode::InvalidRequest;
        arbiterAI::AudioTranscriptionResponse response{};
        const ErrorCode code=ai.transcribe(request, response);
        if(code == ErrorCode::Success)
            std::cout<<response.text<<"\nseconds="<<response.duration<<'\n';
        return code;
    }
    if(action == "speech")
    {
        arbiterAI::SpeechRequest request;
        request.model=model;
        request.input="The library is open on Saturday.";
        request.voice="alba";
        request.speed=1;
        request.responseFormat="wav";
        arbiterAI::SpeechResponse response{};
        const ErrorCode code=ai.synthesizeSpeech(request, response);
        if(code != ErrorCode::Success)
            return code;
        if(response.format != "wav" || !writeBytes(path, response.audio))
            return ErrorCode::InvalidRequest;
        std::cout<<"Wrote "<<response.audio.size()<<" WAV bytes to "<<path<<'\n';
        return code;
    }
    arbiterAI::ImageGenerationRequest request;
    request.model=model;
    request.prompt="a red fox in the snow";
    request.size="384x384";
    request.n=1;
    request.steps=8;
    request.seed=0;
    arbiterAI::ImageGenerationResponse response{};
    const ErrorCode code=ai.generateImage(request, response);
    if(code != ErrorCode::Success)
        return code;
    std::vector<uint8_t> png;
    if(response.images.size() != 1 || !arbiterAI::base64Decode(response.images[0].b64Json, png) ||
        !writeBytes(path, png))
        return ErrorCode::InvalidRequest;
    std::cout<<"Wrote "<<png.size()<<" PNG bytes to "<<path<<'\n';
    return code;
}
}

int main(int argc, char **argv)
{
    if(argc < 3 || argc > 4)
    {
        std::cerr<<"Usage: arbiter-loom-example CONFIG_DIRECTORY "
            "text|stream|chat|vision|embedding|transcribe|speech|image [INPUT_OR_OUTPUT_FILE]\n";
        return 1;
    }
    const std::string action=argv[2];
    const bool text=action == "text" || action == "stream" || action == "chat";
    const bool media=action == "vision" || action == "transcribe" ||
        action == "speech" || action == "image";
    if((!text && !media && action != "embedding") || (media && argc != 4))
        return 1;
    const std::string model="loom-" + (text ? std::string("text") :
        action == "transcribe" ? std::string("recognition") : action);
    arbiterAI::RemoteConfigOptions remote;
    remote.enabled=false;
    remote.localPath=std::filesystem::path(argv[1]) / "unused-remote-cache";
    arbiterAI::ModelManager::setDefaultConfigSync(false);
    arbiterAI::ModelManager::instance().setConfigSync(false);
    arbiterAI::ArbiterAI ai;
    arbiterAI::ErrorCode code=ai.initialize({argv[1]}, remote);
    if(code == arbiterAI::ErrorCode::Success)
        code=ai.loadModel(model);
    if(code == arbiterAI::ErrorCode::Success)
        code=invoke(ai, action, model, argc == 4 ? argv[3] : "");
    if(code == arbiterAI::ErrorCode::Success)
        code=ai.unloadModel(model);
    const arbiterAI::ErrorCode shutdown=ai.shutdown();
    if(code != arbiterAI::ErrorCode::Success || shutdown != arbiterAI::ErrorCode::Success)
    {
        std::cerr<<"Loom failed: operation="<<static_cast<int>(code)
            <<" shutdown="<<static_cast<int>(shutdown)<<'\n';
        return 2;
    }
    return 0;
}
