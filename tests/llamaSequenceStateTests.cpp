#include "arbiterAI/chatFormat.h"

#include <gtest/gtest.h>
#include <llama.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace arbiterAI
{

// Executable contract for the pinned b12977 sequence API. This deliberately
// bypasses SlotEngine: no session-cache implementation is needed to run it.
class LlamaSequenceStateTest : public ::testing::Test {
protected:
    std::unique_ptr<llama_model, decltype(&llama_model_free)> m_model{nullptr, llama_model_free};
    std::unique_ptr<llama_context, decltype(&llama_free)> m_context{nullptr, llama_free};

    void load(const char *variable, bool hybrid)
    {
        const char *path=std::getenv(variable);
        if(!path||!std::filesystem::is_regular_file(path))
            GTEST_SKIP()<<variable<<" not set or file missing";
        llama_backend_init();
        llama_model_params modelParams=llama_model_default_params();
        modelParams.n_gpu_layers=0;
        m_model.reset(llama_model_load_from_file(path, modelParams));
        ASSERT_NE(m_model, nullptr);
        ASSERT_EQ(llama_model_is_hybrid(m_model.get()), hybrid);

        llama_context_params params=llama_context_default_params();
        params.n_ctx=2048;
        params.n_seq_max=4;
        params.n_rs_seq=0;
        params.n_batch=256;
        params.n_ubatch=64;
        params.n_threads=4;
        params.n_threads_batch=4;
        params.offload_kqv=false;
        params.op_offload=false;
        params.flash_attn_type=LLAMA_FLASH_ATTN_TYPE_DISABLED;
        m_context.reset(llama_init_from_model(m_model.get(), params));
        ASSERT_NE(m_context, nullptr);
    }

    std::vector<llama_token> tokenize(const std::string &text)
    {
        const llama_vocab *vocab=llama_model_get_vocab(m_model.get());
        std::vector<llama_token> tokens(text.size()+16);
        int count=llama_tokenize(vocab, text.data(), static_cast<int>(text.size()),
            tokens.data(), static_cast<int>(tokens.size()), true, true);
        EXPECT_GT(count, 0);
        if(count<=0)
            return {};
        tokens.resize(count);
        return tokens;
    }

    void decode(llama_seq_id seq, const std::vector<llama_token> &tokens, int begin, int end)
    {
        ASSERT_GT(end, begin);
        llama_batch batch=llama_batch_init(end-begin, 0, 1);
        for(int i=begin; i<end; ++i)
        {
            const int index=batch.n_tokens++;
            batch.token[index]=tokens[i];
            batch.pos[index]=i;
            batch.n_seq_id[index]=1;
            batch.seq_id[index][0]=seq;
            batch.logits[index]=(i==end-1);
        }
        int result=llama_decode(m_context.get(), batch);
        llama_batch_free(batch);
        ASSERT_EQ(result, 0);
    }

    std::vector<float> logits()
    {
        const float *data=llama_get_logits_ith(m_context.get(), -1);
        if(!data)
        {
            ADD_FAILURE()<<"missing logits";
            return {};
        }
        return {data, data+llama_vocab_n_tokens(llama_model_get_vocab(m_model.get()))};
    }

    void expectLogits(const std::vector<float> &expected, const std::string &phase)
    {
        const std::vector<float> actual=logits();
        ASSERT_EQ(actual.size(), expected.size());
        ASSERT_FALSE(actual.empty());
        float maxError=0;
        for(size_t i=0; i<actual.size(); ++i)
        {
            ASSERT_TRUE(std::isfinite(actual[i]));
            ASSERT_TRUE(std::isfinite(expected[i]));
            maxError=std::max(maxError, std::abs(actual[i]-expected[i]));
        }
        // Keep cold decode boundaries identical: quantized CPU matrix/vector
        // kernels can differ when a cold reference uses different batch sizes.
        RecordProperty(phase+"_max_logit_error", std::to_string(maxError));
        EXPECT_LT(maxError, 0.002f)<<phase<<": restored logits differ from cold prefill";
    }

    std::vector<uint8_t> save(llama_seq_id seq, llama_state_seq_flags flags)
    {
        std::vector<uint8_t> state(llama_state_seq_get_size_ext(m_context.get(), seq, flags));
        EXPECT_FALSE(state.empty());
        const size_t written=llama_state_seq_get_data_ext(m_context.get(), state.data(), state.size(), seq, flags);
        EXPECT_EQ(written, state.size());
        return state;
    }

    void restore(llama_seq_id seq, const std::vector<uint8_t> &state, llama_state_seq_flags flags)
    {
        ASSERT_EQ(llama_state_seq_set_data_ext(m_context.get(), state.data(), state.size(), seq, flags), state.size());
    }

    void clear(llama_seq_id seq)
    {
        ASSERT_TRUE(llama_memory_seq_rm(llama_get_memory(m_context.get()), seq, -1, -1));
        ASSERT_EQ(llama_memory_seq_pos_max(llama_get_memory(m_context.get()), seq), -1);
    }

    void proveExactMessageBoundary()
    {
        std::string error;
        std::unique_ptr<ChatFormat> format=ChatFormat::create(m_model.get(), "", error);
        ASSERT_NE(format, nullptr)<<error;
        ChatInputs inputs;
        inputs.messages={{"system", "Remember red orange yellow green blue violet. Follow the guidelines."},
            {"user", "Name the first colour."}};
        const std::unique_ptr<ChatSession> original=format->start(inputs, error);
        ASSERT_NE(original, nullptr)<<error;
        inputs.messages.back().content="Reverse the colours and name the last one.";
        const std::unique_ptr<ChatSession> changed=format->start(inputs, error);
        ASSERT_NE(changed, nullptr)<<error;

        // These two fixture templates were audited: this system/user input is
        // emitted in order. This does not infer support for arbitrary jinja.
        const std::string system="<|im_start|>system\n"+inputs.messages.front().content+"<|im_end|>\n";
        ASSERT_EQ(original->prompt(), system+"<|im_start|>user\nName the first colour.<|im_end|>\n"
            +original->generationPrompt());
        ASSERT_EQ(changed->prompt(), system+"<|im_start|>user\n"+inputs.messages.back().content
            +"<|im_end|>\n"+changed->generationPrompt());
        const std::vector<llama_token> a=tokenize(original->prompt());
        const std::vector<llama_token> b=tokenize(changed->prompt());
        // Find an exact byte endpoint in the actual whole-prompt tokens.
        // No independently tokenized/truncated message supplies the token count.
        std::string pieces;
        size_t boundary=0;
        const llama_vocab *vocab=llama_model_get_vocab(m_model.get());
        for(size_t i=0; i<a.size(); ++i)
        {
            std::vector<char> piece(256);
            int count=llama_token_to_piece(vocab, a[i], piece.data(), piece.size(), 0, true);
            if(count<0)
            {
                piece.resize(-count);
                count=llama_token_to_piece(vocab, a[i], piece.data(), piece.size(), 0, true);
            }
            ASSERT_GE(count, 0);
            pieces.append(piece.data(), count);
            if(pieces==system)
                boundary=i+1;
        }
        ASSERT_EQ(pieces, original->prompt());
        ASSERT_GT(boundary, 0u);
        ASSERT_LT(boundary, std::min(a.size(), b.size()));
        ASSERT_TRUE(std::equal(a.begin(), a.begin()+boundary, b.begin()));
        const int n=static_cast<int>(boundary);
        const int end=static_cast<int>(a.size());
        llama_memory_t memory=llama_get_memory(m_context.get());
        ASSERT_NO_FATAL_FAILURE(decode(0, a, 0, n));
        const std::vector<uint8_t> boundaryState=save(0, LLAMA_STATE_SEQ_FLAGS_NONE);
        ASSERT_NO_FATAL_FAILURE(decode(0, a, n, end));

        const std::vector<llama_token> neighbor=tokenize("An independent neighbor remembers the moon.");
        ASSERT_NO_FATAL_FAILURE(decode(1, neighbor, 0, static_cast<int>(neighbor.size())));
        const std::vector<uint8_t> neighborState=save(1, LLAMA_STATE_SEQ_FLAGS_NONE);
        ASSERT_NO_FATAL_FAILURE(clear(0));
        const std::vector<llama_token> replacement=tokenize("Unrelated replacement about bread and yeast.");
        ASSERT_NO_FATAL_FAILURE(decode(0, replacement, 0, static_cast<int>(replacement.size())));
        const std::vector<uint8_t> replacementState=save(0, LLAMA_STATE_SEQ_FLAGS_NONE);

        ASSERT_NO_FATAL_FAILURE(restore(2, boundaryState, LLAMA_STATE_SEQ_FLAGS_NONE));
        ASSERT_EQ(llama_memory_seq_pos_max(memory, 2), n-1);
        ASSERT_NO_FATAL_FAILURE(decode(2, b, n, static_cast<int>(b.size())));
        const std::vector<float> restoredLogits=logits();
        ASSERT_NO_FATAL_FAILURE(decode(3, b, 0, n));
        ASSERT_NO_FATAL_FAILURE(decode(3, b, n, static_cast<int>(b.size())));
        ASSERT_NO_FATAL_FAILURE(expectLogits(restoredLogits, "exact_boundary"));
        EXPECT_EQ(save(1, LLAMA_STATE_SEQ_FLAGS_NONE), neighborState);
        EXPECT_EQ(save(0, LLAMA_STATE_SEQ_FLAGS_NONE), replacementState);
        RecordProperty("boundary_tokens", n);
        RecordProperty("boundary_host_bytes", std::to_string(boundaryState.size()));
    }

    void proveTransfer(bool hybrid)
    {
        const std::string prefix="User: Review this list and remember the order.\n"
            "red orange yellow green blue violet silver gold copper iron.\n"
            "one two three four five six seven eight nine ten.\n";
        const std::vector<llama_token> original=tokenize(prefix+
            "Assistant: I remember the list. The first color is red and the last number is ten.\n");
        const std::vector<llama_token> changed=tokenize(prefix+
            "User: Instead, reverse the list and explain the first three entries.\nAssistant:");
        size_t shared=0;
        while(shared<std::min(original.size(), changed.size())&&original[shared]==changed[shared])
            ++shared;
        ASSERT_GT(shared, 16u);
        ASSERT_LT(shared, original.size());
        ASSERT_LT(shared, changed.size());
        const int anchor=static_cast<int>(shared)-8;
        const int final=static_cast<int>(original.size());
        llama_memory_t memory=llama_get_memory(m_context.get());

        ASSERT_NO_FATAL_FAILURE(decode(0, original, 0, anchor));
        const llama_pos anchorMin=llama_memory_seq_pos_min(memory, 0);
        const llama_pos anchorMax=llama_memory_seq_pos_max(memory, 0);
        const std::vector<uint8_t> anchorState=save(0, LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY);
        ASSERT_NO_FATAL_FAILURE(decode(0, original, anchor, final));
        const std::vector<uint8_t> completed=save(0, LLAMA_STATE_SEQ_FLAGS_NONE);

        const std::vector<llama_token> neighbor=tokenize(
            "User: An independent conversation about the moon, stars and planets.\nAssistant: The moon");
        const int neighborAnchor=static_cast<int>(neighbor.size())-4;
        ASSERT_NO_FATAL_FAILURE(decode(1, neighbor, 0, neighborAnchor));
        const std::vector<uint8_t> neighborState=save(1, LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY);
        ASSERT_NO_FATAL_FAILURE(decode(1, neighbor, neighborAnchor, static_cast<int>(neighbor.size())));

        // Displace A with unrelated B. Keep B and the neighbor alive while
        // restoring A to sequence 2, which has never contained its KV.
        ASSERT_NO_FATAL_FAILURE(clear(0));
        const std::vector<llama_token> unrelated=tokenize(
            "User: Write a recipe for bread with flour, yeast, salt and water.\nAssistant: Mix");
        ASSERT_NO_FATAL_FAILURE(decode(0, unrelated, 0, static_cast<int>(unrelated.size())));
        ASSERT_NO_FATAL_FAILURE(restore(2, completed, LLAMA_STATE_SEQ_FLAGS_NONE));
        ASSERT_EQ(llama_memory_seq_pos_max(memory, 2), final-1);
        ASSERT_EQ(llama_memory_seq_pos_max(memory, 0), static_cast<int>(unrelated.size())-1);
        ASSERT_EQ(llama_memory_seq_pos_max(memory, 1), static_cast<int>(neighbor.size())-1);

        // Full state supplies KV, but fresh logits require decoding a suffix.
        std::vector<llama_token> continued=original;
        continued.push_back(changed.back());
        ASSERT_NO_FATAL_FAILURE(decode(2, continued, final, final+1));
        const std::vector<float> resumedLogits=logits();
        ASSERT_NO_FATAL_FAILURE(decode(3, continued, 0, anchor));
        ASSERT_NO_FATAL_FAILURE(decode(3, continued, anchor, final));
        ASSERT_NO_FATAL_FAILURE(decode(3, continued, final, final+1));
        ASSERT_NO_FATAL_FAILURE(expectLogits(resumedLogits, "continuation"));
        ASSERT_NO_FATAL_FAILURE(clear(3));

        // Recurrent final state alone cannot roll back to the shared prefix.
        // A partial anchor works only after the full snapshot supplies retained
        // attention KV; its metadata must travel with the host entry.
        ASSERT_NO_FATAL_FAILURE(clear(2));
        ASSERT_NO_FATAL_FAILURE(restore(2, completed, LLAMA_STATE_SEQ_FLAGS_NONE));
        if(hybrid)
            ASSERT_FALSE(llama_memory_seq_rm(memory, 2, anchor, -1));
        ASSERT_NO_FATAL_FAILURE(restore(2, anchorState, LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY));
        ASSERT_TRUE(llama_memory_seq_rm(memory, 2, anchor, -1));
        ASSERT_EQ(llama_memory_seq_pos_min(memory, 2), anchorMin);
        ASSERT_EQ(llama_memory_seq_pos_max(memory, 2), anchorMax);
        ASSERT_NO_FATAL_FAILURE(decode(2, changed, anchor, static_cast<int>(changed.size())));
        const std::vector<float> divergentLogits=logits();
        ASSERT_NO_FATAL_FAILURE(decode(3, changed, 0, anchor));
        ASSERT_NO_FATAL_FAILURE(decode(3, changed, anchor, static_cast<int>(changed.size())));
        ASSERT_NO_FATAL_FAILURE(expectLogits(divergentLogits, "rollback"));
        ASSERT_NO_FATAL_FAILURE(clear(3));

        // The still-resident neighbor's older checkpoint remains usable.
        ASSERT_NO_FATAL_FAILURE(restore(1, neighborState, LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY));
        ASSERT_TRUE(llama_memory_seq_rm(memory, 1, neighborAnchor, -1));
        ASSERT_NO_FATAL_FAILURE(decode(1, neighbor, neighborAnchor, static_cast<int>(neighbor.size())));
        const std::vector<float> neighborLogits=logits();
        ASSERT_NO_FATAL_FAILURE(decode(3, neighbor, 0, neighborAnchor));
        ASSERT_NO_FATAL_FAILURE(decode(3, neighbor, neighborAnchor, static_cast<int>(neighbor.size())));
        ASSERT_NO_FATAL_FAILURE(expectLogits(neighborLogits, "neighbor"));

        RecordProperty("full_host_bytes", std::to_string(completed.size()));
        RecordProperty("partial_anchor_bytes", std::to_string(anchorState.size()));
        RecordProperty("completed_tokens", final);
        RecordProperty("shared_tokens", static_cast<int>(shared));
        RecordProperty("anchor_tokens", anchor);
    }
};

TEST_F(LlamaSequenceStateTest, AttentionTransfersFullStateAndRollbackToAnotherSequence)
{
    load("NOTHINK_MODEL_PATH", false);
    if(!m_context)
        return;
    proveTransfer(false);
}

TEST_F(LlamaSequenceStateTest, HybridTransfersFullStateAndRollbackToAnotherSequence)
{
    load("MTP_MODEL_PATH", true);
    if(!m_context)
        return;
    proveTransfer(true);
}

TEST_F(LlamaSequenceStateTest, AttentionExactSystemBoundaryTransfersAfterSourceOverwrite)
{
    load("NOTHINK_MODEL_PATH", false);
    if(!m_context)
        return;
    proveExactMessageBoundary();
}

TEST_F(LlamaSequenceStateTest, HybridExactSystemBoundaryTransfersAfterSourceOverwrite)
{
    load("MTP_MODEL_PATH", true);
    if(!m_context)
        return;
    proveExactMessageBoundary();
}

} // namespace arbiterAI
