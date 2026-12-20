#pragma once

#include <stdint.h>
#include <memory>
#include <string>
#include <vector>

#include "config.hpp"

// One "DATA" entry: { url: { title_id, region, name, version, release, size, min_fw, cover_url } }
struct Item
{
    std::string url;
    std::string titleId;
    std::string region;
    std::string name;
    std::string version;
    std::string release;
    std::string minFw;
    std::string coverUrl;
    uint64_t size = 0;
    int kind = KIND_GAMES;
    bool selfUpdate = false;   // signed FPKGi V2 update (see selfupdate.hpp)
    bool ignoreSpace = false;  // queued with "Try anyway": the free-space rule only logs
    std::string expectSha256;  // lowercase hex, from the signed manifest
    std::string contentId;     // optional "content_id" (store lookups)
    // Optional metadata fields of the entry (description, genres, publisher, release_date, age_rating),
    // null when it has none; see metadata.hpp.
    std::shared_ptr<const JValue> meta;
};

struct Catalog
{
    std::vector<Item> items;
    int counts[KIND_COUNT] = {0};
    int fromWeb[KIND_COUNT] = {0};
};

// Loads every ContentJSONs/*.json (and the web URLs when populateViaWeb) on a worker thread.
void StartCatalogLoad();
// Same load on the calling thread (start-up, during the splash); onStatus runs at every status change.
void LoadCatalogSync(void (*onStatus)());
bool CatalogLoaded();
double CatalogProgress();     // 0..1, lists done so far
void JoinCatalogLoad();       // joins the loader thread once CatalogLoaded()
std::string CatalogStatus(); // progress text while loading
// Only valid once CatalogLoaded() is true; the UI thread owns it from then on.
Catalog &GetCatalog();

// Asks the list again (portal headers included) for a fresh signed URL of item. Worker-thread safe.
bool RefreshItemUrl(const Item &item, std::string &freshUrl);

int ParseContentJson(const std::string &text, int kind, std::vector<Item> &out, std::string *error);
std::string NormalizeRegion(const std::string &region); // upper-cased, trimmed
const char *KindLabel(int kind);                        // "Game", "Update", "DLC"...

// Old lists put the type in the name ("[UPD v1.18] Game", "[DLC] Pack", "[APP] X"); portal v2 lists
// don't (the type comes from the endpoint). Names are shown without that tag either way.
std::string StripTypePrefix(const std::string &name);
std::string DisplayName(const Item &item);
// Name for BGFT and the log (English): "Game (Update v1.18)", "Pack (DLC)", "Game".
std::string TaskTitle(const Item &item);
// Name on screen (queue, Downloads, toasts), translated: "Game (Update v1.18)"; DLCs and games as listed.
std::string ShownTitle(const Item &item);
// File name stem for downloads: FPKGi 1.x names ("[UPD v1.18] Game") also when the list has no tag,
// so update, DLC and game packages of one title never share a file name.
std::string PackageFileStem(const Item &item);
