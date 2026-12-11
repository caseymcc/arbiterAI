#include "arbiterAI/huggingFace.h"

#include <cpr/cpr.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <regex>

namespace arbiterAI
{
namespace huggingface
{

namespace
{

const char *HUB="https://huggingface.co";
const int64_t MIB=1024*1024;
const int BASE_CONTEXT=4096;
const int DEFAULT_CONTEXT_CAP=32768;
const size_t HEADER_BYTES=256*1024;

std::string toUpper(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::toupper(c); });
    return text;
}

std::string toLower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::tolower(c); });
    return text;
}

bool endsWith(const std::string &text, const std::string &suffix)
{
    return text.size()>=suffix.size()&&text.compare(text.size()-suffix.size(), suffix.size(), suffix)==0;
}

std::string fileName(const std::string &path)
{
    size_t slash=path.find_last_of('/');
    return slash==std::string::npos?path:path.substr(slash+1);
}

std::string parentName(const std::string &path)
{
    size_t slash=path.find_last_of('/');
    if(slash==std::string::npos)
        return "";
    std::string parent=path.substr(0, slash);
    return fileName(parent);
}

/// File stem without ".gguf" and without a "-00001-of-00003" shard suffix.
std::string variantStem(const std::string &path)
{
    static const std::regex shardRe("-[0-9]{5}-of-[0-9]{5}$");

    std::string stem=fileName(path);
    if(endsWith(toLower(stem), ".gguf"))
        stem=stem.substr(0, stem.size()-5);
    return std::regex_replace(stem, shardRe, "");
}

double bytesPerElement(const std::string &kvCacheType)
{
    if(kvCacheType=="q8_0") return 34.0/32.0;
    if(kvCacheType=="q4_0") return 18.0/32.0;
    if(kvCacheType=="f32") return 4.0;
    return 2.0;
}

int roundUpMb(double mb, int step)
{
    return static_cast<int>(std::ceil(mb/step))*step;
}

std::string formatParameters(int64_t count)
{
    if(count<=0)
        return "";

    char text[32];
    if(count>=1000000000LL)
    {
        double billions=count/1e9;
        std::snprintf(text, sizeof(text), billions>=10?"%.0fB":"%.1fB", billions);
    }
    else
    {
        std::snprintf(text, sizeof(text), "%.0fM", count/1e6);
    }
    return text;
}

cpr::Header hubHeaders()
{
    cpr::Header headers{{"User-Agent", "arbiterAI/1.0"}};
    std::string token=accessToken();
    if(!token.empty())
        headers["Authorization"]="Bearer "+token;
    return headers;
}

/// Next page URL from a Link header (`<url>; rel="next"`), empty if none.
std::string nextPageUrl(const cpr::Header &headers)
{
    auto it=headers.find("link");
    if(it==headers.end())
        return "";

    static const std::regex nextRe("<([^>]+)>\\s*;\\s*rel=\"next\"");
    std::smatch match;
    if(std::regex_search(it->second, match, nextRe))
        return match[1].str();
    return "";
}

std::string hubError(const cpr::Response &response, const std::string &repo)
{
    if(response.error)
        return "Could not reach huggingface.co: "+response.error.message;
    if(response.status_code==401||response.status_code==403)
    {
        // The Hub answers 401 for a repo that doesn't exist, so the two can't be told apart.
        return accessToken().empty()
            ?"No model repo '"+repo+"' on huggingface.co, or it is private (set HF_TOKEN for the server to read private repos)."
            :"No model repo '"+repo+"' on huggingface.co that the configured HF_TOKEN can read.";
    }
    if(response.status_code==404)
        return "No model repo '"+repo+"' on huggingface.co.";
    return "huggingface.co returned HTTP "+std::to_string(response.status_code)+" for '"+repo+"'.";
}

/// Bounds-checked reader over a (possibly truncated) GGUF buffer.
class GgufReader {
public:
    explicit GgufReader(const std::string &bytes) : m_bytes(bytes) {}

    bool ok() const { return m_ok; }

    template<typename T>
    T read()
    {
        T value{};
        if(!m_ok||m_pos+sizeof(T)>m_bytes.size())
        {
            m_ok=false;
            return value;
        }
        std::memcpy(&value, m_bytes.data()+m_pos, sizeof(T));
        m_pos+=sizeof(T);
        return value;
    }

    std::string readString()
    {
        uint64_t length=read<uint64_t>();
        if(!m_ok||length>m_bytes.size()-m_pos)
        {
            m_ok=false;
            return "";
        }
        std::string value=m_bytes.substr(m_pos, length);
        m_pos+=length;
        return value;
    }

    void skip(uint64_t count)
    {
        if(!m_ok||count>m_bytes.size()-m_pos)
        {
            m_ok=false;
            return;
        }
        m_pos+=count;
    }

private:
    const std::string &m_bytes;
    size_t m_pos=0;
    bool m_ok=true;
};

enum GgufType : uint32_t
{
    U8=0, I8=1, U16=2, I16=3, U32=4, I32=5, F32=6, BOOL=7, STRING=8, ARRAY=9, U64=10, I64=11, F64=12
};

int scalarSize(uint32_t type)
{
    switch(type)
    {
        case U8: case I8: case BOOL: return 1;
        case U16: case I16: return 2;
        case U32: case I32: case F32: return 4;
        case U64: case I64: case F64: return 8;
        default: return 0;
    }
}

/// Integer value of a scalar; for an array of integers, its largest element.
bool readInteger(GgufReader &reader, uint32_t type, int64_t &value)
{
    switch(type)
    {
        case U8: value=reader.read<uint8_t>(); return true;
        case I8: value=reader.read<int8_t>(); return true;
        case U16: value=reader.read<uint16_t>(); return true;
        case I16: value=reader.read<int16_t>(); return true;
        case U32: value=reader.read<uint32_t>(); return true;
        case I32: value=reader.read<int32_t>(); return true;
        case U64: value=static_cast<int64_t>(reader.read<uint64_t>()); return true;
        case I64: value=reader.read<int64_t>(); return true;
        default: return false;
    }
}

void skipValue(GgufReader &reader, uint32_t type)
{
    if(type==STRING)
    {
        reader.readString();
    }
    else if(type==ARRAY)
    {
        uint32_t itemType=reader.read<uint32_t>();
        uint64_t count=reader.read<uint64_t>();
        if(itemType==STRING)
        {
            for(uint64_t i=0; i<count&&reader.ok(); ++i)
                reader.readString();
        }
        else
        {
            int size=scalarSize(itemType);
            if(size==0)
                reader.skip(UINT64_MAX);
            else
                reader.skip(count*static_cast<uint64_t>(size));
        }
    }
    else
    {
        int size=scalarSize(type);
        reader.skip(size==0?UINT64_MAX:static_cast<uint64_t>(size));
    }
}

/// Fetch the first bytes of a file (enough for its metadata), without
/// downloading the rest even if the server ignores the Range header.
bool fetchHead(const std::string &url, std::string &bytes, std::string &error)
{
    cpr::Header headers=hubHeaders();
    headers["Range"]="bytes=0-"+std::to_string(HEADER_BYTES-1);

    bytes.clear();
    cpr::Response response=cpr::Get(
        cpr::Url{url},
        cpr::Redirect{50, true, false, cpr::PostRedirectFlags::POST_ALL},
        headers,
        cpr::ConnectTimeout{std::chrono::seconds(30)},
        cpr::Timeout{std::chrono::seconds(60)},
        cpr::WriteCallback([&bytes](const std::string_view &data, intptr_t) -> bool
        {
            bytes.append(data.data(), data.size());
            return bytes.size()<HEADER_BYTES;
        }));

    if(bytes.size()>=4)
        return true;

    error=response.error?response.error.message:"HTTP "+std::to_string(response.status_code);
    return false;
}

const GgufVariant *findVariant(const RepoInfo &info, const std::string &quantization)
{
    for(const GgufVariant &variant:info.variants)
    {
        if(variant.quantization==quantization)
            return &variant;
    }
    return nullptr;
}

const RepoFile *findProjector(const RepoInfo &info, const std::string &path)
{
    for(const RepoFile &file:info.projectors)
    {
        if(file.path==path)
            return &file;
    }
    return nullptr;
}

nlohmann::json fileEntry(const RepoInfo &info, const RepoFile &file)
{
    return {
        {"url", resolveUrl(info.repo, info.revision, file.path)},
        {"sha256", file.sha256},
        {"filename", info.repo+"/"+file.path}
    };
}

} // namespace

int64_t GgufVariant::totalBytes() const
{
    int64_t total=0;
    for(const RepoFile &file:files)
        total+=file.sizeBytes;
    return total;
}

bool GgufArchitecture::hasKvShape() const
{
    return blockCount>0&&(headCountKv>0||headCount>0)
        &&(keyLength>0||(embeddingLength>0&&headCount>0));
}

double GgufArchitecture::kvBytesPerToken(double bytesPerElement) const
{
    if(!hasKvShape())
        return 0.0;

    int64_t layers=blockCount;
    if(fullAttentionInterval>1)
        layers=(blockCount+fullAttentionInterval-1)/fullAttentionInterval;

    int64_t kvHeads=headCountKv>0?headCountKv:headCount;
    int64_t key=keyLength>0?keyLength:embeddingLength/headCount;
    int64_t value=valueLength>0?valueLength:key;

    return static_cast<double>(layers*kvHeads*(key+value))*bytesPerElement;
}

std::string accessToken()
{
    for(const char *name:{"HF_TOKEN", "HUGGING_FACE_HUB_TOKEN"})
    {
        const char *value=std::getenv(name);
        if(value&&*value)
            return value;
    }
    return "";
}

bool isHubUrl(const std::string &url)
{
    static const std::regex hubRe("^https://(www\\.)?(huggingface\\.co|hf\\.co)(/|$)", std::regex::icase);
    return std::regex_search(url, hubRe);
}

bool parseRepoReference(const std::string &input, std::string &repo, std::string &revision, std::string &error)
{
    std::string text=input;
    text.erase(0, text.find_first_not_of(" \t\r\n"));
    text.erase(text.find_last_not_of(" \t\r\n")+1);

    size_t cut=text.find_first_of("?#");
    if(cut!=std::string::npos)
        text=text.substr(0, cut);

    static const std::regex prefixRe("^(https?://)?(www\\.)?(huggingface\\.co|hf\\.co)/", std::regex::icase);
    text=std::regex_replace(text, prefixRe, "");
    if(text.rfind("hf://", 0)==0)
        text=text.substr(5);

    std::vector<std::string> parts;
    size_t start=0;
    while(start<=text.size())
    {
        size_t slash=text.find('/', start);
        std::string part=text.substr(start, slash==std::string::npos?std::string::npos:slash-start);
        if(!part.empty())
            parts.push_back(part);
        if(slash==std::string::npos)
            break;
        start=slash+1;
    }

    if(parts.size()>=1&&(parts[0]=="datasets"||parts[0]=="spaces"))
    {
        error="That is a Hugging Face "+parts[0].substr(0, parts[0].size()-1)+", not a model repo.";
        return false;
    }
    if(parts.size()<2)
    {
        error="Enter a model repo as owner/name or its huggingface.co URL.";
        return false;
    }

    static const std::regex nameRe("^[A-Za-z0-9][A-Za-z0-9._-]*$");
    if(!std::regex_match(parts[0], nameRe)||!std::regex_match(parts[1], nameRe))
    {
        error="'"+parts[0]+"/"+parts[1]+"' is not a valid repo name.";
        return false;
    }

    repo=parts[0]+"/"+parts[1];
    revision="main";
    if(parts.size()>=4&&(parts[2]=="tree"||parts[2]=="blob"||parts[2]=="resolve"))
        revision=parts[3];
    return true;
}

std::string quantizationFromPath(const std::string &path)
{
    static const std::regex quantRe(
        "(?:^|[-_.])((?:UD-)?(?:I?Q[0-9](?:_[A-Z0-9]+)*|BF16|F16|F32|MXFP4(?:_MOE)?|TQ[0-9]_[0-9]))$");

    std::smatch match;
    std::string stem=toUpper(variantStem(path));
    if(std::regex_search(stem, match, quantRe))
        return match[1].str();

    std::string parent=toUpper(parentName(path));
    if(!parent.empty()&&std::regex_search(parent, match, quantRe))
        return match[1].str();

    return variantStem(path);
}

bool isProjectorPath(const std::string &path)
{
    return toLower(fileName(path)).find("mmproj")!=std::string::npos;
}

void groupRepoFiles(const nlohmann::json &tree, std::vector<GgufVariant> &variants, std::vector<RepoFile> &projectors)
{
    variants.clear();
    projectors.clear();

    // Keyed by directory + stem, so two models sharing a quantization label
    // in one repo stay separate.
    std::map<std::string, GgufVariant> grouped;

    if(!tree.is_array())
        return;

    for(const nlohmann::json &entry:tree)
    {
        if(!entry.is_object()||entry.value("type", "")!="file")
            continue;

        RepoFile file;
        file.path=entry.value("path", "");
        if(!endsWith(toLower(file.path), ".gguf"))
            continue;

        file.sizeBytes=entry.value("size", static_cast<int64_t>(0));
        if(entry.contains("lfs")&&entry["lfs"].is_object())
        {
            file.sha256=entry["lfs"].value("oid", "");
            file.sizeBytes=entry["lfs"].value("size", file.sizeBytes);
        }

        if(isProjectorPath(file.path))
        {
            projectors.push_back(file);
            continue;
        }
        if(toLower(fileName(file.path)).find("imatrix")!=std::string::npos)
            continue;

        std::string parent=file.path.substr(0, file.path.find_last_of('/')==std::string::npos?0:file.path.find_last_of('/'));
        GgufVariant &variant=grouped[parent+"/"+variantStem(file.path)];
        variant.quantization=quantizationFromPath(file.path);
        variant.files.push_back(file);
    }

    std::map<std::string, int> labelCount;
    for(auto &[key, variant]:grouped)
    {
        std::sort(variant.files.begin(), variant.files.end(),
            [](const RepoFile &a, const RepoFile &b) { return a.path<b.path; });
        labelCount[variant.quantization]++;
    }

    for(auto &[key, variant]:grouped)
    {
        if(labelCount[variant.quantization]>1)
            variant.quantization=variantStem(variant.files.front().path);
        variants.push_back(variant);
    }

    std::sort(variants.begin(), variants.end(),
        [](const GgufVariant &a, const GgufVariant &b) { return a.totalBytes()<b.totalBytes(); });
    std::sort(projectors.begin(), projectors.end(),
        [](const RepoFile &a, const RepoFile &b) { return a.path<b.path; });
}

bool parseGgufHeader(const std::string &bytes, GgufArchitecture &arch)
{
    arch=GgufArchitecture();

    if(bytes.size()<4||bytes.compare(0, 4, "GGUF")!=0)
        return false;

    GgufReader reader(bytes);
    reader.skip(4);
    uint32_t version=reader.read<uint32_t>();
    if(version<2)
        return false;
    reader.read<uint64_t>(); // tensor count
    uint64_t keyCount=reader.read<uint64_t>();

    for(uint64_t i=0; i<keyCount&&reader.ok(); ++i)
    {
        std::string key=reader.readString();
        uint32_t type=reader.read<uint32_t>();
        if(!reader.ok())
            break;

        if(key=="general.architecture"&&type==STRING)
        {
            arch.architecture=reader.readString();
            continue;
        }

        std::string prefix=arch.architecture+".";
        if(arch.architecture.empty()||key.rfind(prefix, 0)!=0)
        {
            skipValue(reader, type);
            continue;
        }

        std::string field=key.substr(prefix.size());
        int64_t *target=nullptr;
        if(field=="context_length") target=&arch.contextLength;
        else if(field=="block_count") target=&arch.blockCount;
        else if(field=="embedding_length") target=&arch.embeddingLength;
        else if(field=="attention.head_count") target=&arch.headCount;
        else if(field=="attention.head_count_kv") target=&arch.headCountKv;
        else if(field=="attention.key_length") target=&arch.keyLength;
        else if(field=="attention.value_length") target=&arch.valueLength;
        else if(field=="full_attention_interval") target=&arch.fullAttentionInterval;

        if(!target)
        {
            skipValue(reader, type);
            continue;
        }

        if(type==ARRAY)
        {
            // Per-layer values (e.g. head_count_kv): the largest is a safe bound.
            uint32_t itemType=reader.read<uint32_t>();
            uint64_t count=reader.read<uint64_t>();
            int64_t largest=0;
            for(uint64_t n=0; n<count&&reader.ok(); ++n)
            {
                int64_t value=0;
                if(!readInteger(reader, itemType, value))
                {
                    reader.skip(UINT64_MAX);
                    break;
                }
                largest=std::max(largest, value);
            }
            *target=largest;
        }
        else if(!readInteger(reader, type, *target))
        {
            skipValue(reader, type);
        }
    }

    return !arch.architecture.empty();
}

std::string resolveUrl(const std::string &repo, const std::string &revision, const std::string &path)
{
    std::string encoded;
    for(char c:path)
    {
        if(c==' ')
            encoded+="%20";
        else
            encoded+=c;
    }
    return std::string(HUB)+"/"+repo+"/resolve/"+revision+"/"+encoded;
}

ErrorCode inspectRepo(const std::string &reference, RepoInfo &info, std::string &error)
{
    info=RepoInfo();
    if(!parseRepoReference(reference, info.repo, info.revision, error))
        return ErrorCode::InvalidRequest;

    cpr::Response summary=cpr::Get(
        cpr::Url{std::string(HUB)+"/api/models/"+info.repo+"?expand%5B%5D=gguf&expand%5B%5D=gated"},
        hubHeaders(),
        cpr::ConnectTimeout{std::chrono::seconds(15)},
        cpr::Timeout{std::chrono::seconds(30)});

    if(summary.error||summary.status_code!=200)
    {
        error=hubError(summary, info.repo);
        return summary.error?ErrorCode::NetworkError:ErrorCode::InvalidRequest;
    }

    nlohmann::json summaryJson=nlohmann::json::parse(summary.text, nullptr, false);
    if(summaryJson.is_object())
    {
        if(summaryJson.contains("gated"))
            info.gated=summaryJson["gated"].is_string()||(summaryJson["gated"].is_boolean()&&summaryJson["gated"].get<bool>());
        if(summaryJson.contains("gguf")&&summaryJson["gguf"].is_object())
        {
            const nlohmann::json &gguf=summaryJson["gguf"];
            info.architecture=gguf.value("architecture", "");
            if(gguf.contains("context_length")&&gguf["context_length"].is_number_integer())
                info.contextLength=gguf["context_length"].get<int64_t>();
            if(gguf.contains("total")&&gguf["total"].is_number_integer())
                info.parameterCount=gguf["total"].get<int64_t>();
        }
    }

    nlohmann::json tree=nlohmann::json::array();
    std::string url=std::string(HUB)+"/api/models/"+info.repo+"/tree/"+info.revision+"?recursive=true";
    for(int page=0; !url.empty()&&page<20; ++page)
    {
        cpr::Response listing=cpr::Get(
            cpr::Url{url},
            hubHeaders(),
            cpr::ConnectTimeout{std::chrono::seconds(15)},
            cpr::Timeout{std::chrono::seconds(60)});

        if(listing.error||listing.status_code!=200)
        {
            error=listing.status_code==404
                ?"Revision '"+info.revision+"' was not found in '"+info.repo+"'."
                :hubError(listing, info.repo);
            return listing.error?ErrorCode::NetworkError:ErrorCode::InvalidRequest;
        }

        nlohmann::json entries=nlohmann::json::parse(listing.text, nullptr, false);
        if(entries.is_array())
            tree.insert(tree.end(), entries.begin(), entries.end());
        url=nextPageUrl(listing.header);
    }

    groupRepoFiles(tree, info.variants, info.projectors);
    if(info.variants.empty())
    {
        error="'"+info.repo+"' has no GGUF model files. llama.cpp needs GGUF: look for a repo of GGUF quantizations "
            "(often named <model>-GGUF).";
        return ErrorCode::InvalidRequest;
    }

    // Any variant carries the same architecture metadata; the smallest is fastest to reach.
    std::string headBytes;
    std::string headError;
    const RepoFile &first=info.variants.front().files.front();
    if(fetchHead(resolveUrl(info.repo, info.revision, first.path), headBytes, headError))
    {
        if(!parseGgufHeader(headBytes, info.gguf))
            spdlog::warn("[huggingface] {}: could not read the GGUF header of {}", info.repo, first.path);
    }
    else
    {
        spdlog::warn("[huggingface] {}: could not fetch the GGUF header of {}: {}", info.repo, first.path, headError);
    }

    if(!info.gguf.architecture.empty())
        info.architecture=info.gguf.architecture;
    if(info.gguf.contextLength>0)
        info.contextLength=info.gguf.contextLength;

    std::string name=info.repo.substr(info.repo.find('/')+1);
    static const std::regex ggufSuffixRe("[-_.]gguf$", std::regex::icase);
    info.suggestedName=std::regex_replace(name, ggufSuffixRe, "");

    return ErrorCode::Success;
}

int minimumVramMb(const RepoInfo &info, const GgufVariant &variant, const std::string &projector,
    const std::string &kvCacheType)
{
    double mb=static_cast<double>(variant.totalBytes())/MIB;

    const RepoFile *projectorFile=projector.empty()?nullptr:findProjector(info, projector);
    if(projectorFile)
        mb+=static_cast<double>(projectorFile->sizeBytes)/MIB;

    double kvPerToken=info.gguf.kvBytesPerToken(bytesPerElement(kvCacheType));
    mb+=kvPerToken>0?kvPerToken*BASE_CONTEXT/MIB:1024.0;
    mb+=512.0; // compute buffers

    return roundUpMb(mb, 256);
}

bool buildModelConfig(const RepoInfo &info, const AddRequest &request, nlohmann::json &modelJson, std::string &error)
{
    std::string name=request.modelName;
    name.erase(0, name.find_first_not_of(" \t"));
    name.erase(name.find_last_not_of(" \t")+1);
    if(name.empty())
    {
        error="Enter a name for the model.";
        return false;
    }
    if(request.quantizations.empty())
    {
        error="Select at least one variant.";
        return false;
    }
    if(request.kvCacheType!="f16"&&request.kvCacheType!="q8_0"&&request.kvCacheType!="q4_0")
    {
        error="KV cache type must be f16, q8_0 or q4_0.";
        return false;
    }

    const RepoFile *projector=nullptr;
    if(!request.projector.empty())
    {
        projector=findProjector(info, request.projector);
        if(!projector)
        {
            error="Projector '"+request.projector+"' is not in '"+info.repo+"'.";
            return false;
        }
    }

    int64_t context=info.contextLength>0?info.contextLength:BASE_CONTEXT;
    double kvPerToken=info.gguf.kvBytesPerToken(bytesPerElement(request.kvCacheType));
    int vramPer1k=kvPerToken>0?static_cast<int>(std::ceil(kvPerToken*1024/MIB)):0;

    nlohmann::json variants=nlohmann::json::array();
    for(const std::string &quantization:request.quantizations)
    {
        const GgufVariant *variant=findVariant(info, quantization);
        if(!variant)
        {
            error="Variant '"+quantization+"' is not in '"+info.repo+"'.";
            return false;
        }

        int minVram=minimumVramMb(info, *variant, request.projector, request.kvCacheType);
        int recommended=vramPer1k>0
            ?roundUpMb(minVram+vramPer1k*((DEFAULT_CONTEXT_CAP-BASE_CONTEXT)/1024.0), 1024)
            :roundUpMb(minVram*1.2, 1024);

        nlohmann::json variantJson={
            {"quantization", variant->quantization},
            {"file_size_mb", static_cast<int>(std::ceil(static_cast<double>(variant->totalBytes())/MIB))},
            {"min_vram_mb", minVram},
            {"recommended_vram_mb", recommended},
            {"download", fileEntry(info, variant->files.front())}
        };

        if(variant->files.size()>1)
        {
            nlohmann::json files=nlohmann::json::array();
            for(const RepoFile &file:variant->files)
                files.push_back(fileEntry(info, file));
            variantJson["files"]=files;
        }

        if(projector)
        {
            nlohmann::json projectorJson=fileEntry(info, *projector);
            projectorJson["file_size_mb"]=static_cast<int>(std::ceil(static_cast<double>(projector->sizeBytes)/MIB));
            variantJson["mmproj"]=projectorJson;
        }

        variants.push_back(variantJson);
    }

    int64_t defaultContext=request.defaultContext>0
        ?std::min<int64_t>(request.defaultContext, context)
        :std::min<int64_t>(context, DEFAULT_CONTEXT_CAP);
    int64_t maxOutput=std::min<int64_t>(context, DEFAULT_CONTEXT_CAP);

    nlohmann::json runtimeOptions={{"n_gpu_layers", 99}};
    if(request.kvCacheType!="f16")
    {
        // Quantized V cache needs flash attention in llama.cpp.
        runtimeOptions["flash_attn"]=true;
        runtimeOptions["kv_cache_type_k"]=request.kvCacheType;
        runtimeOptions["kv_cache_type_v"]=request.kvCacheType;
    }
    if(projector)
        runtimeOptions["mmproj_use_gpu"]=true;

    nlohmann::json hardware={{"min_system_ram_mb", 8192}};
    std::string parameters=formatParameters(info.parameterCount);
    if(!parameters.empty())
        hardware["parameter_count"]=parameters;

    modelJson={
        {"model", name},
        {"provider", "llama"},
        {"mode", "chat"},
        {"ranking", 50},
        {"input_modalities", projector?nlohmann::json{"text", "image"}:nlohmann::json{"text"}},
        {"context_window", context},
        {"default_context", defaultContext},
        {"max_tokens", maxOutput},
        {"max_input_tokens", context},
        {"max_output_tokens", maxOutput},
        {"hardware_requirements", hardware},
        {"runtime_options", runtimeOptions},
        {"variants", variants}
    };

    if(vramPer1k>0)
    {
        modelJson["context_scaling"]={
            {"base_context", BASE_CONTEXT},
            {"max_context", context},
            {"vram_per_1k_context_mb", vramPer1k}
        };
    }

    return true;
}

} // namespace huggingface
} // namespace arbiterAI
