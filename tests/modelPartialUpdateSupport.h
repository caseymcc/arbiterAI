#ifndef _ARBITERAI_MODELPARTIALUPDATESUPPORT_H_
#define _ARBITERAI_MODELPARTIALUPDATESUPPORT_H_

#include <nlohmann/json.hpp>
#include <string>

namespace arbiterAI
{
namespace test
{

inline nlohmann::json partialUpdateModel(const std::string &name)
{
    return {
        {"model", name}, {"provider", "mock"}, {"ranking", 92}, {"api_format", "think_tags"},
        {"mode", "chat"}, {"api_base", "https://example.com/v1"}, {"api_key", "fixture-key"},
        {"context_window", 32768}, {"default_context", 8192}, {"max_tokens", 2048},
        {"max_input_tokens", 30000}, {"max_output_tokens", 4096}, {"examples_as_sys_msg", true},
        {"pricing", {{"prompt_token_cost", 0.001}, {"completion_token_cost", 0.002}}},
        {"input_modalities", {"text", "image"}},
        {"backend_priority", {"vulkan", "cuda"}}, {"disabled_backends", {"rocm"}},
        {"compatibility", {{"min_client_version", "0.1.10"}, {"max_client_version", "0.1.20"}}},
        {"variants", {{{"quantization", "Q8_0"}, {"file_size_mb", 38},
            {"download", {{"url", ""}, {"filename", "model.gguf"}}}}}},
        {"lora_adapters", {{{"name", "adapter"}, {"scale", 0.5},
            {"download", {{"url", ""}, {"filename", "adapter.gguf"}}}}}},
        {"runtime_options", {
            {"n_threads", 7}, {"n_batch", 128}, {"flash_attn", true}, {"chat_template", "fixture"},
            {"tensor_split", {1.0, 2.0}},
            {"sampling", {{"temperature", 0.8}, {"top_p", 0.91}, {"repeat_last_n", 64},
                {"samplers", {"top_k", "top_p", "temperature"}}}},
            {"speculative", {{"n_max", 6}, {"n_min", 2}, {"draft_model", "draft"}}}
        }}
    };
}

}
}

#endif//_ARBITERAI_MODELPARTIALUPDATESUPPORT_H_
