#include "arbiterAI/llamaSampler.h"
#include "arbiterAI/runtimeOptions.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <map>
#include <string>

namespace arbiterAI
{

namespace
{

/// Options holding \p sampling as their sampling group.
RuntimeOptions samplingOptions(const nlohmann::json &sampling)
{
    RuntimeOptions options;
    std::vector<std::string> errors;
    EXPECT_TRUE(parseRuntimeOptions({{"sampling", sampling}}, options, errors))<<(errors.empty()?"":errors.front());
    return options;
}

/// The sampling fields \p request sets, by the request's names.
nlohmann::json samplingFields(const CompletionRequest &request)
{
    nlohmann::json fields=nlohmann::json::object();
    nlohmann::json requestJson=request;
    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
    {
        if(spec.group==SamplingGroup&&requestJson.contains(spec.name))
            fields[spec.name]=requestJson[spec.name];
    }
    return fields;
}

CompletionRequest emptyRequest()
{
    CompletionRequest request;
    request.model="m";
    return request;
}

} // namespace

TEST(LlamaSamplingDefaultsTest, RequestWinsOverConfigAndGguf)
{
    CompletionRequest request=emptyRequest();
    request.temperature=0.2;
    request.top_k=5;
    CompletionRequest resolved=withSamplingDefaults(request,
        samplingOptions({{"temperature", 0.6}, {"top_k", 20}}),
        samplingOptions({{"temperature", 1.0}, {"top_k", 64}}));

    EXPECT_EQ(resolved.temperature, std::optional<double>(0.2));
    EXPECT_EQ(resolved.top_k, std::optional<int>(5));
}

TEST(LlamaSamplingDefaultsTest, ConfigWinsOverGguf)
{
    CompletionRequest resolved=withSamplingDefaults(emptyRequest(),
        samplingOptions({{"temperature", 0.6}, {"top_k", 20}, {"samplers", {"top_k", "temperature"}}}),
        samplingOptions({{"temperature", 1.0}, {"top_k", 64}, {"samplers", {"min_p", "temperature"}}}));

    EXPECT_EQ(resolved.temperature, std::optional<double>(0.6));
    EXPECT_EQ(resolved.top_k, std::optional<int>(20));
    EXPECT_EQ(resolved.samplers, (std::optional<std::vector<std::string>>({"top_k", "temperature"})));
}

TEST(LlamaSamplingDefaultsTest, GgufFillsWhatTheConfigLeavesUnset)
{
    CompletionRequest resolved=withSamplingDefaults(emptyRequest(),
        samplingOptions({{"top_k", 20}}),
        samplingOptions({{"temperature", 1.0}, {"top_k", 64}, {"min_p", 0.1}}));

    EXPECT_EQ(resolved.temperature, std::optional<double>(1.0));
    EXPECT_EQ(resolved.top_k, std::optional<int>(20));
    EXPECT_EQ(resolved.min_p, std::optional<double>(0.1));
}

TEST(LlamaSamplingDefaultsTest, UnsetEverywhereStaysUnsetForLlamaCppsDefault)
{
    CompletionRequest resolved=withSamplingDefaults(emptyRequest(), RuntimeOptions(), RuntimeOptions());
    EXPECT_EQ(samplingFields(resolved), nlohmann::json::object());
    EXPECT_FALSE(resolved.temperature.has_value());
}

/// Every option of the sampling group reaches the request field of its name,
/// from the config and from the GGUF.
TEST(LlamaSamplingDefaultsTest, EverySamplingOptionFillsItsRequestField)
{
    nlohmann::json sample=llamaSamplingDefaults();
    // values other than the defaults, so a field left at its default shows
    sample["temperature"]=0.3;
    sample["top_k"]=7;
    sample["top_p"]=0.5;
    sample["min_p"]=0.2;
    sample["typical_p"]=0.7;
    sample["top_n_sigma"]=1.5;
    sample["min_keep"]=2;
    sample["repeat_penalty"]=1.2;
    sample["repeat_last_n"]=32;
    sample["presence_penalty"]=0.5;
    sample["frequency_penalty"]=0.25;
    sample["dry_multiplier"]=0.8;
    sample["dry_base"]=2.0;
    sample["dry_allowed_length"]=3;
    sample["dry_penalty_last_n"]=128;
    sample["dry_sequence_breakers"]={"."};
    sample["xtc_probability"]=0.5;
    sample["xtc_threshold"]=0.2;
    sample["mirostat"]=2;
    sample["mirostat_tau"]=4.0;
    sample["mirostat_eta"]=0.2;
    sample["dynatemp_range"]=0.5;
    sample["dynatemp_exponent"]=1.5;
    sample["samplers"]={"top_k", "temperature"};

    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
    {
        if(spec.group==SamplingGroup)
            EXPECT_TRUE(sample.contains(spec.name))<<spec.name<<" has no sample value";
    }

    EXPECT_EQ(samplingFields(withSamplingDefaults(emptyRequest(), samplingOptions(sample), RuntimeOptions())), sample);
    EXPECT_EQ(samplingFields(withSamplingDefaults(emptyRequest(), RuntimeOptions(), samplingOptions(sample))), sample);
}

TEST(LlamaSamplingDefaultsTest, GgufSamplingKeysAreRead)
{
    std::map<std::string, std::string> metadata={
        {"general.sampling.temp", "0.600000"},
        {"general.sampling.top_k", "20"},
        {"general.sampling.top_p", "0.950000"},
        {"general.sampling.min_p", "0.000000"},
        {"general.sampling.xtc_probability", "0.100000"},
        {"general.sampling.xtc_threshold", "0.200000"},
        {"general.sampling.penalty_repeat", "1.100000"},
        {"general.sampling.penalty_last_n", "128"},
        {"general.sampling.mirostat", "2"},
        {"general.sampling.mirostat_tau", "4.000000"},
        {"general.sampling.mirostat_eta", "0.200000"},
        {"general.sampling.sequence", "top_k;top_p;temperature"},
        {"general.sampling.unrelated", "1"}
    };
    RuntimeOptions gguf=ggufSamplingDefaults([&metadata](const std::string &key) -> std::optional<std::string>
    {
        auto it=metadata.find(key);
        if(it==metadata.end())
            return std::nullopt;
        return it->second;
    });

    nlohmann::json expected={
        {"temperature", 0.6}, {"top_k", 20}, {"top_p", 0.95}, {"min_p", 0.0},
        {"xtc_probability", 0.1}, {"xtc_threshold", 0.2},
        {"repeat_penalty", 1.1}, {"repeat_last_n", 128},
        {"mirostat", 2}, {"mirostat_tau", 4.0}, {"mirostat_eta", 0.2},
        {"samplers", {"top_k", "top_p", "temperature"}}
    };
    EXPECT_EQ(runtimeOptionsToJson(gguf), nlohmann::json({{"sampling", expected}}));
}

TEST(LlamaSamplingDefaultsTest, GgufValuesThatDoNotParseAreLeftOut)
{
    std::map<std::string, std::string> metadata={
        {"general.sampling.temp", "warm"},
        {"general.sampling.top_k", "2.5"},
        {"general.sampling.sequence", ""}
    };
    RuntimeOptions gguf=ggufSamplingDefaults([&metadata](const std::string &key) -> std::optional<std::string>
    {
        auto it=metadata.find(key);
        if(it==metadata.end())
            return std::nullopt;
        return it->second;
    });
    EXPECT_EQ(runtimeOptionsToJson(gguf), nlohmann::json::object());
}

TEST(LlamaSamplingDefaultsTest, GgufValuesOutsideTheRangeAreLeftOut)
{
    std::map<std::string, std::string> metadata={
        {"general.sampling.mirostat", "3"},
        {"general.sampling.top_p", "1.500000"},
        {"general.sampling.penalty_last_n", "-2"},
        {"general.sampling.top_k", "20"}
    };
    RuntimeOptions gguf=ggufSamplingDefaults([&metadata](const std::string &key) -> std::optional<std::string>
    {
        auto it=metadata.find(key);
        if(it==metadata.end())
            return std::nullopt;
        return it->second;
    });
    EXPECT_EQ(runtimeOptionsToJson(gguf), nlohmann::json({{"sampling", {{"top_k", 20}}}}));
}

TEST(LlamaSamplingDefaultsTest, RequestFieldsOutsideTheRegistryAreRefused)
{
    nlohmann::json valid={
        {"mirostat", 2}, {"repeat_last_n", -1}, {"dry_penalty_last_n", 128}, {"samplers", {"top_k", "temperature"}},
        {"logit_bias", {{"15", -100.0}}}, {"ignore_eos", true}
    };
    std::vector<std::string> errors;
    EXPECT_TRUE(checkSamplingFields(valid, errors))<<(errors.empty()?"":errors.front());

    for(const nlohmann::json &invalid:{
        nlohmann::json{{"mirostat", 3}}, nlohmann::json{{"repeat_last_n", -2}}, nlohmann::json{{"dry_penalty_last_n", -5}},
        nlohmann::json{{"samplers", {"top_k", "bogus"}}}, nlohmann::json{{"top_k", "many"}}})
    {
        errors.clear();
        EXPECT_FALSE(checkSamplingFields(invalid, errors))<<invalid.dump();
        ASSERT_EQ(errors.size(), 1u)<<invalid.dump();
        EXPECT_NE(errors.front().find(invalid.begin().key()), std::string::npos)<<errors.front();
    }
}

TEST(LlamaSamplingDefaultsTest, RequestSpeculativeFieldsUseLlamaServersNamesAndTheRegistrysRanges)
{
    CompletionRequest request;
    speculativeFieldsFromJson(nlohmann::json{{"speculative.n_max", 4}, {"speculative.n_min", 2}}, request);
    EXPECT_EQ(request.speculative_n_max, 4);
    EXPECT_EQ(request.speculative_n_min, 2);
    nlohmann::json written;
    speculativeFieldsToJson(written, request);
    EXPECT_EQ(written, nlohmann::json({{"speculative.n_max", 4}, {"speculative.n_min", 2}}));

    std::vector<std::string> errors;
    EXPECT_TRUE(checkSamplingFields(nlohmann::json{{"n_max", 0}, {"n_min", 3}}, errors, SpeculativeGroup))
        <<(errors.empty()?"":errors.front());
    for(const nlohmann::json &invalid:{nlohmann::json{{"n_max", -1}}, nlohmann::json{{"n_min", -2}}})
    {
        errors.clear();
        EXPECT_FALSE(checkSamplingFields(invalid, errors, SpeculativeGroup))<<invalid.dump();
        ASSERT_EQ(errors.size(), 1u)<<invalid.dump();
        EXPECT_NE(errors.front().find(invalid.begin().key()), std::string::npos)<<errors.front();
    }
}

TEST(LlamaSamplingDefaultsTest, HistoryWindowIsAtMostTheTrainingContext)
{
    EXPECT_EQ(historyWindow(64, 4096), 64);
    EXPECT_EQ(historyWindow(0, 4096), 0);
    EXPECT_EQ(historyWindow(-1, 4096), 4096);
    EXPECT_EQ(historyWindow(500000000, 4096), 4096);
}

/// The registry's defaults are llama.cpp's: an unset field gets the default the
/// catalog and the schema show.
TEST(LlamaSamplingDefaultsTest, RegistryDefaultsAreLlamaCpps)
{
    nlohmann::json defaults=llamaSamplingDefaults();
    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
    {
        if(spec.group!=SamplingGroup)
            continue;
        ASSERT_TRUE(defaults.contains(spec.name))<<spec.name;
        if(defaults[spec.name].is_number_float())
            EXPECT_FLOAT_EQ(spec.defaultValue.get<float>(), defaults[spec.name].get<float>())<<spec.name;
        else
            EXPECT_EQ(spec.defaultValue, defaults[spec.name])<<spec.name;
    }
}

TEST(LlamaSamplingDefaultsTest, RegistrySamplerNamesAreLlamaCpps)
{
    const RuntimeOptionSpec *samplers=findRuntimeOption("samplers", SamplingGroup);
    ASSERT_NE(samplers, nullptr);
    for(const std::string &name:samplers->validValues)
        EXPECT_TRUE(isLlamaSamplerName(name))<<name;
    EXPECT_FALSE(isLlamaSamplerName("bogus"));
}

} // namespace arbiterAI
