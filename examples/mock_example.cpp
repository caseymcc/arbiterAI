#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/chatClient.h"
#include "arbiterAI/modelManager.h"

#include <iostream>
#include <string>

int main(int argc, char **argv)
{
    if(argc > 2 || (argc==2 && std::string(argv[1])!="--offline"))
    {
        std::cerr<<"Usage: arbiterAI-mock [--offline]\nRun from the repository root.\n";
        return 1;
    }
    if(argc==2)
        arbiterAI::ModelManager::instance().setConfigSync(false);

    arbiterAI::ArbiterAI ai;
    arbiterAI::ErrorCode result=ai.initialize({"examples/config"});
    if(result!=arbiterAI::ErrorCode::Success)
    {
        std::cerr<<"Failed to initialize examples/config: "<<static_cast<int>(result)<<"\n";
        return 1;
    }

    std::cout<<"ArbiterAI Mock Provider Example\n";
    for(const std::string &model:{"mock-model", "mock-chat"})
    {
        arbiterAI::ChatConfig config;
        config.model=model;
        std::shared_ptr<arbiterAI::ChatClient> client=ai.createChatClient(config);
        if(!client)
        {
            std::cerr<<"Failed to create chat client for "<<model<<"\n";
            return 1;
        }

        arbiterAI::CompletionRequest request;
        request.messages={{"user", "What is 2 + 2? <echo>4</echo>"}};
        arbiterAI::CompletionResponse response;
        result=client->completion(request, response);
        if(result!=arbiterAI::ErrorCode::Success || response.text!="4")
        {
            std::cerr<<"Echo completion failed for "<<model<<": "<<static_cast<int>(result)<<"\n";
            return 1;
        }
        std::cout<<model<<" assistant: "<<response.text<<"\n";

        // Start a fresh conversation so earlier echo tags do not select the reply.
        client->clearHistory();
        request.messages={{"user", "Count to five <echo>one, two, three, four, five</echo>"}};
        std::string streamed;
        bool done=false;
        result=client->streamingCompletion(request, [&](const std::string &chunk, bool finished)
        {
            streamed+=chunk;
            done=finished;
        });
        if(result!=arbiterAI::ErrorCode::Success || !done || streamed!="one, two, three, four, five")
        {
            std::cerr<<"Streaming echo failed for "<<model<<": "<<static_cast<int>(result)<<"\n";
            return 1;
        }
        std::cout<<model<<" streaming: "<<streamed<<"\n";
        std::cout<<"Conversation history: "<<client->getHistorySize()<<" messages\n";

        arbiterAI::UsageStats stats;
        result=client->getUsageStats(stats);
        if(result!=arbiterAI::ErrorCode::Success)
            return 1;
        std::cout<<"Completions: "<<stats.completionCount<<", tokens: "<<stats.totalTokens<<"\n";
    }
    std::cout<<"All mock examples completed successfully!\n";
    return 0;
}
