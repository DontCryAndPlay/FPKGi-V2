// Host test of ParseContentJson (src/content.cpp): which catalog entries are kept, and their title ids.
#include "../src/content.hpp"
#include "../src/install_paths.hpp"
#include <stdio.h>

// what content.cpp's loaders need, unused here
bool FetchContentJson(const std::string &, std::string &, long *) { return false; }
bool PortalEnabled() { return false; }
bool PortalIsPortalUrl(const std::string &) { return false; }
std::string PortalJsonUrl(int) { return ""; }
void PortalSetStatus(const std::string &) {}
std::string PortalStablePath(const std::string &u) { return u; }
std::string ProperFormatUrl(const std::string &u) { return u; }
bool IsValidUrl(const std::string &) { return true; }
extern "C" int sceKernelInstallExceptionHandler(int, void (*)(int, void *)) { return 0; }

static int s_fail = 0;
#define CHECK(x) \
    do \
    { \
        if (!(x)) \
        { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); \
            s_fail = 1; \
        } \
    } while (0)

int main()
{
    const char *json = R"({"DATA": {
        "https://example.com/a.pkg": {"name": "Plain", "title_id": "CUSA12345", "size": 1},
        "https://example.com/b.pkg": {"name": "Lower case", "title_id": " cusa12345 ", "size": 1},
        "https://example.com/c.pkg": {"name": "Dash", "title_id": "CUSA-12345", "size": 1},
        "https://example.com/d.pkg": {"name": "Suffix", "title_id": "CUSA12345_00", "size": 1},
        "https://example.com/e.pkg": {"name": "Content id", "title_id": "EP0001-CUSA54321_00-0000000000000000", "size": 1},
        "https://example.com/f.pkg": {"name": "Path", "title_id": "../../x", "size": 1},
        "https://example.com/g.pkg": {"name": "Empty", "title_id": "", "size": 1},
        "https://example.com/h.pkg": {"title_id": "CUSA12345", "size": 1}
    }})";
    std::vector<Item> items;
    int n = ParseContentJson(json, KIND_GAMES, items, nullptr);
    CHECK(n == 7 && items.size() == 7); // the one without a name is dropped, as in FPKGi
    const char *want[] = {"CUSA12345", "CUSA12345", "CUSA12345", "CUSA12345", "CUSA54321", "", ""};
    for (size_t i = 0; i < items.size() && i < 7; i++)
    {
        if (items[i].titleId != want[i])
            printf("entry %zu (%s): title id \"%s\", want \"%s\"\n", i, items[i].name.c_str(), items[i].titleId.c_str(), want[i]);
        CHECK(items[i].titleId == want[i]);
        CHECK(items[i].titleId.empty() || PlainTitleId(items[i].titleId));
    }
    if (s_fail)
        return 1;
    printf("content_parse_test: ok\n");
    return 0;
}
