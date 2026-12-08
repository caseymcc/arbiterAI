/**
 * @file mtmdHash.cpp
 * @brief The SHA-256 helper libmtmd's helpers call.
 *
 * mtmd-helper.cpp ids each decoded bitmap with the SHA-256 (hex) of its file,
 * through a hash_sha256_hex() that upstream compiles outside libmtmd and that
 * no installed llama.cpp archive holds.  Like llamaBuildInfo.cpp, it is
 * supplied from the archive linked after libmtmd.  arbiterAI's KV record
 * reads this id (MultimodalPrompt), so it must be the real hash.
 */

#include <picosha2.h>

#include <cstddef>
#include <string>

std::string hash_sha256_hex(const void *data, size_t len)
{
    const unsigned char *bytes=static_cast<const unsigned char *>(data);
    return picosha2::hash256_hex_string(bytes, bytes+len);
}
