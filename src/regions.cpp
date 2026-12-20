#include "regions.hpp"
#include <ctype.h>

namespace
{
const char *const kRegionNames[] = {"Asia", "Europe", "Japan", "USA"};

std::string Lower(std::string s)
{
    for (char &c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}
} // namespace

std::string RegionConfigName(const std::string &code)
{
    if (code == "ASIA" || code == "AS")
        return "Asia";
    if (code == "EUR" || code == "EU")
        return "Europe";
    if (code == "JAP" || code == "JPN" || code == "JP")
        return "Japan";
    if (code == "USA" || code == "US")
        return "USA";
    return "";
}

bool RegionFree(const std::string &code)
{
    return code.empty() || code == "UNK" || code == "???" || code == "ALL";
}

bool RegionPicked(const std::vector<std::string> &config, const std::string &option)
{
    std::string want = Lower(option);
    for (const std::string &r : config)
        if (Lower(r) == want)
            return true;
    return false;
}

// FPKGi's FilterByRegion; a code outside the four is listed when config.json names it.
bool RegionListed(const std::vector<std::string> &config, const std::string &code)
{
    if (RegionFree(code))
        return true;
    std::string name = RegionConfigName(code);
    return RegionPicked(config, name.empty() ? code : name);
}

std::vector<std::string> RegionOptionList(const std::set<std::string> &catalogCodes, const std::vector<std::string> &config)
{
    std::vector<std::string> options(kRegionNames, kRegionNames + 4);
    for (const std::string &code : catalogCodes)
        if (!RegionFree(code) && RegionConfigName(code).empty() && !RegionPicked(options, code))
            options.push_back(code);
    for (const std::string &r : config)
        if (!RegionPicked(options, r))
            options.push_back(r);
    return options;
}
