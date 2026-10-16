#include "arbiterAI/fileVerifier.h"
#include <picosha2.h>
#include <fstream>
#include <vector>

namespace arbiterAI
{

bool FileVerifier::verifyFile(const std::string &filePath, const std::string &expectedHash)
{
    std::ifstream file(filePath, std::ios::binary);
    if (!file.is_open())
    {
        return false;
    }

    // Hash in chunks: model files are tens of GB, more than the host's RAM.
    picosha2::hash256_one_by_one hasher;
    std::vector<char> buffer(8*1024*1024);

    while(file)
    {
        file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        std::streamsize count=file.gcount();
        if(count>0)
            hasher.process(buffer.begin(), buffer.begin()+count);
    }
    if(file.bad())
        return false;

    hasher.finish();
    std::string hash_hex_str;
    picosha2::get_hash_hex_string(hasher, hash_hex_str);

    return hash_hex_str == expectedHash;
}

} // namespace arbiterAI