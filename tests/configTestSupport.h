#ifndef _ARBITERAI_CONFIGTESTSUPPORT_H_
#define _ARBITERAI_CONFIGTESTSUPPORT_H_

#include <filesystem>
#include <string>

namespace arbiterAI
{
namespace test
{

// Each test owns a different root; the runner never changes cwd.
void installConfigIsolation();
std::filesystem::path configTestRoot();
std::string configPath(const std::string &name);
std::filesystem::path emptyLocalConfig();
std::filesystem::path copiedPinnedDefaults();

}
}

#endif//_ARBITERAI_CONFIGTESTSUPPORT_H_
