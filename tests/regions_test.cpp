// Region filter: catalog codes against config.json names, the extra codes in the Regions list.
#include "../src/regions.hpp"

#include <stdio.h>

static int fails = 0;
#define CHECK(c)                                                  \
    do                                                            \
    {                                                             \
        if (!(c))                                                 \
        {                                                         \
            printf("FAIL line %d: %s\n", __LINE__, #c);           \
            fails++;                                              \
        }                                                         \
    } while (0)

int main()
{
    std::vector<std::string> all = {"Asia", "Europe", "Japan", "USA"}, eu = {"europe"}, none;
    CHECK(RegionListed(all, "EUR") && RegionListed(all, "ASIA") && RegionListed(all, "JAP") && RegionListed(all, "USA"));
    CHECK(RegionListed(eu, "EUR") && !RegionListed(eu, "USA") && !RegionListed(eu, "JAP") && !RegionListed(eu, "ASIA"));
    CHECK(RegionListed(eu, "EU") && RegionListed({"Japan"}, "JPN") && RegionListed({"JAPAN"}, "JP")); // aliases, any case
    for (const char *free : {"", "UNK", "???", "ALL"})
        CHECK(RegionListed(none, free) && RegionListed(eu, free)); // region free: always
    CHECK(!RegionListed(none, "EUR"));
    // A code outside the four is listed when config.json names it.
    CHECK(!RegionListed(eu, "KOR") && RegionListed({"Europe", "kor"}, "KOR"));

    std::vector<std::string> o = RegionOptionList({}, all);
    CHECK(o.size() == 4 && o[0] == "Asia" && o[3] == "USA");
    o = RegionOptionList({"EUR", "KOR", "ALL", "", "HK", "KOR", "JPN"}, eu);
    CHECK(o.size() == 6 && o[4] == "HK" && o[5] == "KOR"); // the four, then the other codes (sorted, once), no EUR / JPN / ALL
    o = RegionOptionList({"KOR"}, {"Europe", "Mars", "kor"}); // config's own entries come last, no duplicate of kor
    CHECK(o.size() == 6 && o[4] == "KOR" && o[5] == "Mars");
    CHECK(RegionPicked({"europe"}, "Europe") && !RegionPicked({"europe"}, "USA"));

    if (fails)
        return 1;
    printf("regions_test: ok\n");
    return 0;
}
