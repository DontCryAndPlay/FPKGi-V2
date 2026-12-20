#pragma once

#include <set>
#include <string>
#include <vector>

// Region codes of the catalogs (ASIA, EUR, JAP, USA, ...) against the names in config.json (FILTERING.REGIONS).
std::string RegionConfigName(const std::string &code); // "Asia" / "Europe" / "Japan" / "USA", "" for any other code
bool RegionFree(const std::string &code);              // no region / unknown / ALL: always listed
bool RegionListed(const std::vector<std::string> &config, const std::string &code);
// The choices of the Regions list: the four names, then the other codes of the catalogs, then config.json's own entries.
std::vector<std::string> RegionOptionList(const std::set<std::string> &catalogCodes, const std::vector<std::string> &config);
bool RegionPicked(const std::vector<std::string> &config, const std::string &option);
