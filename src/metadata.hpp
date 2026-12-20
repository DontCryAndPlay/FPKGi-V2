#pragma once

#include <stdint.h>
#include <string>
#include <vector>

#include "json.hpp"

struct Item;

// Game metadata for the details page, from three sources, first hit wins per field: the catalog
// entry, the metadata DB (APPLICATION.metadataUrl: <base>/<TITLE_ID>.json) and the PlayStation Store
// (by content id). Formats in DECISIONS.md "Game metadata".
// A trailer of the catalog ("videos": [{"url", "width", "height", "duration", "size"}]): MP4 (H.264 + AAC).
struct VideoInfo
{
    std::string url;
    int width = 0, height = 0;
    double duration = 0; // seconds
    uint64_t size = 0;   // bytes
};

struct GameMeta
{
    std::string description;         // plain text, '\n' between paragraphs
    // Where that description comes from when its licence asks for credit (metadata DB "description_source" of the
    // picked language): "Wikipedia" + "CC BY-SA 4.0" -> "Source: Wikipedia, CC BY-SA 4.0" under the text.
    std::string descriptionSource, descriptionLicense, descriptionUrl;
    std::vector<std::string> genres;
    std::string publisher;
    std::string developer;
    std::string releaseDate;         // YYYY-MM-DD
    std::string ageRating;           // "PEGI 18", "ESRB Mature"...
    std::vector<std::string> ageDescriptors; // "Violence", "In-Game Purchases"...
    std::string starRating;          // users' average of 5, "4.32"
    std::string ratingCount;         // "51309"
    std::string players;             // offline players, "1" or "1-4"
    std::vector<std::string> features; // "Online play optional", "PS4 Pro Enhanced", "PS VR required"...
    std::vector<std::string> screenshots; // image URLs, at most 4 (store ones asked at 480 px wide)
    std::vector<std::string> screenshotsLarge; // parallel to screenshots: a bigger copy for the viewer, "" = none
    std::vector<VideoInfo> videos;             // catalog only (the portal), at most 4
    bool Complete() const;
    bool Empty() const;
};

// ---- pure helpers (tests/metadata_test.cpp) ----

// v may be a value or an object keyed by language ({"en": .., "es": ..}): the entry for lang, then its
// base language ("pt" for "pt-BR"), any "pt-*", "en", the first one.
const JValue *PickLanguage(const JValue *v, const std::string &lang);
// The key PickLanguage chose ("" when v is not a language object).
std::string PickLanguageKey(const JValue *v, const std::string &lang);
// Catalog entry, metadata DB file or a cached part (same field names) -> GameMeta in lang.
GameMeta MetaFromJson(const JValue &obj, const std::string &lang);
JValue MetaToJson(const GameMeta &m);
void MetaMerge(GameMeta &into, const GameMeta &from); // fills only the fields into lacks
// A store GraphQL answer. false with *notFound = true: the store answered without the product.
bool ParseStoreProduct(const std::string &body, GameMeta &out, bool *notFound);
// The store's star rating answer (wcaProductStarRatingRetrive): fills starRating/ratingCount if rated.
bool ParseStoreStarRating(const std::string &body, GameMeta &out);
std::string StripHtml(const std::string &html);            // tags out, <br> -> '\n', entities decoded
std::string CapText(const std::string &text, size_t maxBytes); // cut at a word, UTF-8 safe, "..." added
std::string StoreReleaseDate(const std::string &iso);      // "2016-11-17T23:00:00Z" -> "2016-11-18"
// Store locales to try for a content id's region (EP/UP/JP/HP) and the UI language, best first.
std::vector<std::string> StoreLocales(const std::string &contentId, const std::string &lang);
bool IsContentId(const std::string &s);       // "EP0114-CUSA05179_00-KFGAME0000000001"
std::string ContentIdIn(const std::string &text); // first content id inside text, "" if none
// "UP0001-CUSA12345_00-0000000000000000": a placeholder label (homebrew), never in the store.
bool ContentIdLabelZero(const std::string &contentId);
std::string PkgHeaderContentId(const std::string &head); // from a pkg's first 0x64 bytes
std::string StoreQueryUrl(const std::string &contentId, bool starRating = false);
// Colour class of an age rating text for its badge: 1 green (PEGI 3/7, ESRB E/E10+), 2 orange (PEGI 12/16,
// ESRB T), 3 red (PEGI 18, ESRB M/AO), 0 grey (rating pending, unknown system). Other systems by their age number.
int AgeRatingTone(const std::string &rating);
// Compact text for a list row: "ESRB Mature" -> "ESRB M"; anything else as it is.
std::string AgeRatingShort(const std::string &rating);

// ---- UI thread ----

// The details page of item opened: loads the cache or starts the background fetch when the catalog
// doesn't already give every field. Never called for the whole list.
void MetaOpen(const Item &item);
// Merged metadata for item in the current language; *loading while a fetch for it runs.
const GameMeta &MetaFor(const Item &item, bool *loading);
// The age rating a list row can show without fetching or reading the cache per frame: the catalog field, else
// the rating seen when a details page was fetched (small index file, read once). "" when unknown.
std::string MetaAgeRating(const Item &item);
