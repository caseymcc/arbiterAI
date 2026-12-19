#include <llama.h>
#include <ggml-backend.h>
#include <common.h>
#include <chat.h>
#include <sampling.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <thread>

// Standalone diagnostic: no arbiterAI headers or library.
int main(int argc, char **argv)
{
    if(argc!=5&&argc!=6)
    {
        std::cerr<<"usage: diagnostic GGUF thinking(0|1) sampler(greedy|common|budget) OUTPUT.json [GPU_LAYERS=99|cpu]\n";
        return 2;
    }
    bool thinking=std::string(argv[2])=="1";
    std::string mode=argv[3];
    if(mode!="greedy"&&mode!="common"&&mode!="budget")
    {
        return 2;
    }
    llama_backend_init();
    ggml_backend_load_all();
    llama_model_params mp=llama_model_default_params();
    bool cpuOnly=argc==6&&std::string(argv[5])=="cpu";
    ggml_backend_dev_t noDevices[]={nullptr};
    mp.n_gpu_layers=cpuOnly?0:argc==6?std::stoi(argv[5]):99;
    if(cpuOnly)
    {
        mp.devices=noDevices;
    }
    mp.load_mode=LLAMA_LOAD_MODE_NONE;
    llama_model *model=llama_model_load_from_file(argv[1], mp);
    if(!model)
    {
        return 3;
    }
    const llama_vocab *vocab=llama_model_get_vocab(model);
    llama_context_params cp=llama_context_default_params();
    cp.n_ctx=4096;
    cp.n_seq_max=1;
    cp.n_threads=cp.n_threads_batch=std::thread::hardware_concurrency();
    cp.n_rs_seq=0;
    if(cpuOnly)
    {
        cp.offload_kqv=false;
        cp.op_offload=false;
    }
    llama_context *ctx=llama_init_from_model(model, cp);
    if(!ctx)
    {
        return 4;
    }
    common_chat_templates_ptr templates=common_chat_templates_init(model, "");
    common_chat_templates_inputs inputs;
    common_chat_msg message;
    message.role="user";
    message.content="What is 2+2? Answer with just the number.";
    inputs.messages={message};
    inputs.reasoning_format=COMMON_REASONING_FORMAT_DEEPSEEK;
    inputs.enable_thinking=thinking;
    common_chat_session session(templates.get(), vocab, inputs);
    std::string prompt=session.prompt().str();
    llama_tokens tokens=common_tokenize(vocab, prompt, true, true);
    nlohmann::json result={
        {"thinking", thinking}, {"mode", mode}, {"gpu_layers", mp.n_gpu_layers}, {"cpu_only", cpuOnly}, {"load_mode", llama_load_mode_name(mp.load_mode)}, {"prompt", prompt}, {"prompt_tokens", tokens},
        {"generation_prompt", session.generation_prompt()},
        {"template", common_chat_templates_source(templates.get())},
        {"context", {{"n_ctx", cp.n_ctx}, {"n_batch", cp.n_batch}, {"n_ubatch", cp.n_ubatch},
            {"n_threads", cp.n_threads}, {"n_threads_batch", cp.n_threads_batch}, {"n_seq_max", cp.n_seq_max},
            {"n_rs_seq", cp.n_rs_seq}, {"swa_full", cp.swa_full}, {"offload_kqv", cp.offload_kqv},
            {"op_offload", cp.op_offload}, {"flash_attn", int(cp.flash_attn_type)},
            {"type_k", int(cp.type_k)}, {"type_v", int(cp.type_v)}, {"kv_unified", cp.kv_unified}}},
        {"steps", nlohmann::json::array()}
    };
    common_params_sampling params;
    char metadata[128];
    if(llama_model_meta_val_str(model, "general.sampling.top_k", metadata, sizeof(metadata))>=0)
    {
        params.top_k=std::stoi(metadata);
    }
    if(llama_model_meta_val_str(model, "general.sampling.penalty_repeat", metadata, sizeof(metadata))>=0)
    {
        params.penalty_repeat=std::stof(metadata);
    }
    params.temp=0;
    params.no_perf=true;
    session.apply_sampling(params);
    if(mode=="budget")
    {
        params.reasoning_budget_tokens=thinking?-1:0;
        params.reasoning_budget_start=common_tokenize(vocab, session.thinking_start_tag(), false, true);
        for(const std::string &tag:session.thinking_end_tags())
        {
            params.reasoning_budget_end.push_back(common_tokenize(vocab, tag, false, true));
        }
        params.reasoning_budget_forced=params.reasoning_budget_end.front();
    }
    common_sampler *sampler=mode=="greedy"?nullptr:common_sampler_init(model, params);
    if(mode!="greedy"&&!sampler)
    {
        return 5;
    }
    if(sampler)
    {
        for(llama_token token:tokens)
        {
            common_sampler_accept(sampler, token, false);
        }
    }
    result["sampling"]={{"temperature", params.temp}, {"seed", params.seed}, {"top_k", params.top_k},
        {"top_p", params.top_p}, {"min_p", params.min_p}, {"repeat_penalty", params.penalty_repeat},
        {"generation_prompt", params.generation_prompt}, {"reasoning_budget_tokens", params.reasoning_budget_tokens},
        {"grammar", common_grammar_value(params.grammar)}};
    llama_batch_ext *batch=llama_batch_ext_init(ctx);
    for(size_t start=0; start<tokens.size();)
    {
        llama_batch_ext_clear(batch);
        size_t count=std::min<size_t>(cp.n_batch, tokens.size()-start);
        for(size_t i=0; i<count; ++i)
        {
            int index=llama_batch_ext_add_token(batch, 0, tokens[start+i]);
            llama_pos pos=start+i;
            llama_batch_ext_set_pos(batch, index, &pos);
            llama_batch_ext_set_output_logits(batch, index, start+i+1==tokens.size());
        }
        if(llama_process(ctx, LLAMA_PROCESS_TYPE_DECODE, batch))
        {
            return 6;
        }
        start+=count;
    }
    std::string raw;
    bool stopped=false;
    int visible=0;
    for(int step=0; step<256; ++step)
    {
        float *logits=llama_get_logits_ith(ctx, -1);
        std::vector<int> ranking(llama_vocab_n_tokens(vocab));
        for(int i=0; i<int(ranking.size()); ++i)
        {
            ranking[i]=i;
        }
        std::partial_sort(ranking.begin(), ranking.begin()+5, ranking.end(),
            [logits](int a, int b) { return logits[a]>logits[b]; });
        int argmax=ranking.front();
        llama_token token=sampler?common_sampler_sample(sampler, ctx, -1):argmax;
        if(sampler)
        {
            common_sampler_accept(sampler, token, true);
        }
        std::string piece=common_token_to_piece(vocab, token, true);
        nlohmann::json top=nlohmann::json::array();
        for(int i=0; i<5; ++i)
        {
            top.push_back({{"id", ranking[i]}, {"piece", common_token_to_piece(vocab, ranking[i], true)}, {"logit", logits[ranking[i]]}});
        }
        result["steps"].push_back({{"id", token}, {"piece", piece}, {"argmax", argmax}, {"top", top}, {"eog", llama_vocab_is_eog(vocab, token)}});
        if(llama_vocab_is_eog(vocab, token))
        {
            stopped=true;
            break;
        }
        raw+=piece;
        if(!common_token_to_piece(vocab, token, false).empty())
        {
            ++visible;
        }
        common_chat_input chunk;
        chunk.append(piece, token);
        session.feed(chunk);
        llama_batch_ext_clear(batch);
        int index=llama_batch_ext_add_token(batch, 0, token);
        llama_pos pos=tokens.size()+step;
        llama_batch_ext_set_pos(batch, index, &pos);
        llama_batch_ext_set_output_logits(batch, index, true);
        if(llama_process(ctx, LLAMA_PROCESS_TYPE_DECODE, batch))
        {
            return 7;
        }
    }
    const common_chat_msg &reply=session.finish();
    result["raw"]=raw;
    result["text"]=reply.content;
    result["reasoningContent"]=reply.reasoning_content;
    result["finishReason"]=stopped?"stop":"length";
    result["usage"]={{"prompt_tokens", tokens.size()}, {"completion_tokens", visible}, {"total_tokens", tokens.size()+visible}};
    std::ofstream(argv[4])<<result.dump(2)<<"\n";
    std::cout<<result.dump()<<"\n";
    llama_batch_ext_free(batch);
    if(sampler)
    {
        common_sampler_free(sampler);
    }
    llama_free(ctx);
    llama_model_free(model);
    llama_backend_free();
}
