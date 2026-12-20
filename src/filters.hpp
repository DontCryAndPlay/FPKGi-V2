#pragma once

#include <map>
#include <string>
#include <vector>

#include "metadata.hpp"

struct Item;

// Search and filters of the browse lists (title text, genres, minimum star rating, age rating, players/modes).
// Metadata comes only from the catalog entry, the metadata DB's index (<metadataUrl>/index.json, once a day)
// and what details pages already fetched (meta/filters.txt): never a store query per title. DECISIONS.md
// "Search and filters".

enum FilterFeature
{
    FEAT_ONLINE = 1,
    FEAT_COOP = 2,
    FEAT_VR = 4,
};

enum FilterMode
{
    MODE_SINGLE = 1, // can be played by one player offline
    MODE_LOCAL = 2,  // 2+ players offline
    MODE_ONLINE = 4,
    MODE_COOP = 8,
    MODE_VR = 16,
    MODE_COUNT = 5,
};

// What the filters know of one title; -1 / 0 / empty = unknown.
struct FilterMeta
{
    std::vector<std::string> genres;
    double rating = -1;          // users' average of 5
    int age = -1;                // minimum age of the rating (PEGI 12 -> 12, ESRB T -> 13), -1 unknown
    int playersLo = 0, playersHi = 0; // offline players, 0 unknown
    int features = -1;           // FEAT_* bits, -1 unknown
    bool Empty() const { return genres.empty() && rating < 0 && age < 0 && playersHi == 0 && features < 0; }
};

struct FilterState
{
    std::string text;                // every word must be in the name or the title id
    std::vector<std::string> genres; // any of them (case-insensitive)
    double minRating = 0;            // 0 = any
    int maxAge = 0;                  // 0 = any, else the rating's age must be <= this
    unsigned modes = 0;              // MODE_* bits, all of them
    bool MetaActive() const { return !genres.empty() || minRating > 0 || maxAge > 0 || modes != 0; }
    bool Active() const { return !text.empty() || MetaActive(); }
};

enum FilterResult
{
    FILTER_NO,
    FILTER_YES,
    FILTER_NO_DATA, // passes what it can check, but lacks the data for an active filter
};

// ---- pure (tests/filters_test.cpp) ----
int AgeYears(const std::string &rating);   // "PEGI 16" 16, "ESRB Teen" 13, "CERO D" 17, "RP"/unknown -1
bool ParsePlayers(const std::string &players, int &lo, int &hi); // "1" 1-1, "1-4" 1-4, "2 - 8" 2-8
int FeaturesOf(const std::vector<std::string> &features);       // tokens ("online", "coop", "vr") or store lines
FilterMeta FilterMetaFrom(const GameMeta &m);
void FilterMetaMerge(FilterMeta &into, const FilterMeta &from); // fills only what into lacks
std::string FoldText(const std::string &text); // lower case, Latin accents dropped, punctuation -> spaces
bool TextMatches(const std::string &query, const std::string &name, const std::string &titleId);
FilterResult FilterMatch(const FilterState &f, const std::string &name, const std::string &titleId, const FilterMeta &meta);
// <metadataUrl>/index.json: {"version": 1, "titles": {"CUSA05179": {...}}} (or the titles object alone).
bool ParseFilterIndex(const std::string &body, const std::string &lang, std::map<std::string, FilterMeta> &out);
// One line of meta/filters.txt and back.
std::string FilterMetaLine(const std::string &titleId, const FilterMeta &m);
bool ParseFilterMetaLine(const std::string &line, std::string &titleId, FilterMeta &m);

// ---- runtime ----
// The lists are up: loads the cached index and the local summary, and downloads the index when it is older
// than a day (background thread). Safe to call again.
void FilterDataStart();
unsigned FilterDataGeneration();  // changes when new filter data arrived
// Catalog fields of base (may be null), then the index, then the local summary.
FilterMeta FilterDataFor(const std::string &titleId, const Item *base);
// A details page got its metadata (fetched or cached): kept for the filters.
void FilterRemember(const std::string &titleId, const GameMeta &merged);
