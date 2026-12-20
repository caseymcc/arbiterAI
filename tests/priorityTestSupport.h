#ifndef _ARBITERAI_TESTS_PRIORITYTESTSUPPORT_H_
#define _ARBITERAI_TESTS_PRIORITYTESTSUPPORT_H_

#include <nlohmann/json.hpp>
#include <vector>

namespace arbiterAI
{
namespace tests
{

inline std::vector<nlohmann::json> invalidPriorities()
{
    return {nullptr, true, false, "10", 0.5, 0.0, -1.0,
        nlohmann::json::parse("-2147483649"), nlohmann::json::parse("2147483648"),
        nlohmann::json::parse("-9223372036854775808"),
        nlohmann::json::parse("18446744073709551615"),
        nlohmann::json::parse("18446744073709551616"),
        nlohmann::json::array(), nlohmann::json::object()};
}

} // namespace tests
} // namespace arbiterAI

#endif
