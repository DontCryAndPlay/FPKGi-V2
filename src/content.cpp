#include "content.hpp"
#include "http.hpp"
#include "install_paths.hpp"
#include "json.hpp"
#include "log.hpp"
#include "i18n.hpp"
#include "portal.hpp"
#include "updates_eval.hpp"

#include <string.h>
#include "util.hpp"

#include <atomic>
#include <mutex>
#include <set>
#include "threads.hpp"

static Catalog s_catalog;
static std::atomic<bool> s_loaded(false);
static std::atomic<int> s_kindsDone(0);
static ThreadHandle s_loader; // joinable: joined once loaded (or before the next load)
static std::mutex s_statusMutex;
static std::string s_status = "Loading...";

static void (*s_statusHook)() = nullptr; // set only by LoadCatalogSync, on its own thread

static void SetStatus(const std::string &text)
{
    {
        std::lock_guard<std::mutex> lock(s_statusMutex);
        s_status = text;
    }
    if (s_statusHook)
        s_statusHook(); // e.g. redraw the splash before the next request
}

std::string CatalogStatus()
{
    std::lock_guard<std::mutex> lock(s_statusMutex);
    return s_status;
}

bool CatalogLoaded()
{
    return s_loaded.load();
}

double CatalogProgress()
{
    return (double)s_kindsDone.load() / KIND_COUNT;
}

void JoinCatalogLoad()
{
    if (s_loader.valid && s_loaded.load())
        JoinThread(s_loader);
}

Catalog &GetCatalog()
{
    return s_catalog;
}

const char *KindLabel(int kind)
{
    static const char *labels[KIND_COUNT] = {"PS1", "PS2", "PSP", "PS5", "Game", "App",
                                             "Update", "DLC", "Demo", "Homebrew", "Emulator", "Theme"};
    return kind >= 0 && kind < KIND_COUNT ? labels[kind] : "?";
}

std::string StripTypePrefix(const std::string &name)
{
    if (name.size() < 3 || name[0] != '[')
        return name;
    size_t close = name.find(']');
    if (close == std::string::npos)
        return name;
    std::string tag = ToUpper(name.substr(1, close - 1));
    static const char *types[] = {"UPD", "UPDATE", "PATCH", "DLC", "APP", "ADDON", "ADD-ON"};
    bool known = false;
    for (const char *t : types)
    {
        size_t n = strlen(t);
        if (tag.compare(0, n, t) == 0 && (tag.size() == n || tag[n] == ' ' || tag[n] == '-' || tag[n] == '_'))
            known = true;
    }
    if (!known)
        return name;
    std::string rest = Trim(name.substr(close + 1));
    return rest.empty() ? name : rest;
}

std::string DisplayName(const Item &item)
{
    return StripTypePrefix(item.name);
}

static std::string ShortVersion(const std::string &version)
{
    long key = VersionKey(version);
    return key >= 0 ? FormatVersionKey(key) : version;
}

std::string ShownTitle(const Item &item)
{
    if (item.kind == KIND_UPDATES)
        return TF("{0} (Update v{1})", {DisplayName(item), ShortVersion(item.version)});
    return DisplayName(item);
}

std::string TaskTitle(const Item &item)
{
    std::string base = DisplayName(item);
    if (item.kind == KIND_UPDATES)
        return base + " (Update v" + ShortVersion(item.version) + ")";
    if (item.kind == KIND_DLC)
        return base + " (DLC)";
    return base;
}

std::string PackageFileStem(const Item &item)
{
    if (StripTypePrefix(item.name) != item.name)
        return item.name; // already tagged (FPKGi 1.x list)
    if (item.kind == KIND_UPDATES)
        return "[UPD v" + ShortVersion(item.version) + "] " + item.name;
    if (item.kind == KIND_DLC)
        return "[DLC] " + item.name;
    return item.name;
}

std::string NormalizeRegion(const std::string &region)
{
    return ToUpper(Trim(region));
}

static std::string Field(const JValue &obj, const char *key)
{
    const JValue *v = obj.Get(key);
    if (!v || v->type == JValue::Null)
        return "";
    return Trim(v->Str());
}

// The first CUSA12345-style id (4 letters, 5 digits) in s, or "".
static std::string FindTitleId(const std::string &s)
{
    for (size_t i = 0; i + 9 <= s.size(); i++)
    {
        bool match = true;
        for (size_t k = 0; k < 9 && match; k++)
        {
            char c = s[i + k];
            match = k < 4 ? (c >= 'A' && c <= 'Z') : (c >= '0' && c <= '9');
        }
        if (match)
            return s.substr(i, 9);
    }
    return "";
}

// A title id with other characters than A-Z / 0-9 (it ends up in file names): the CUSA12345-style id inside it ("CUSA12345_00", a content
// id), or in it without the other characters ("CUSA-12345"), else none (a supported case: the entry stays, without what needs the id).
static std::string UsableTitleId(const std::string &id)
{
    if (id.empty() || PlainTitleId(id))
        return id;
    std::string found = FindTitleId(id), alnum;
    if (!found.empty())
        return found;
    for (char c : id)
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
            alnum += c;
    return FindTitleId(alnum);
}

int ParseContentJson(const std::string &text, int kind, std::vector<Item> &out, std::string *error)
{
    JValue doc;
    if (!JsonParse(text.data(), text.size(), doc, error))
        return -1;

    const JValue *data = doc.Get("DATA");
    if (!data || !data->IsObject())
    {
        if (error)
            *error = "no DATA object";
        return -1;
    }

    int added = 0, adjusted = 0;
    for (size_t i = 0; i < data->items.size(); i++)
    {
        const JValue &entry = data->items[i];
        if (!entry.IsObject())
            continue;

        Item item;
        item.url = Trim(data->keys[i]);
        item.titleId = ToUpper(Field(entry, "title_id"));
        std::string usable = UsableTitleId(item.titleId);
        if (usable != item.titleId)
        {
            if (adjusted++ == 0)
                LogFmt(LOG_WARN, "Catalog: title_id \"%s\" isn't a plain id: using \"%s\"", item.titleId.c_str(), usable.c_str());
            item.titleId = usable;
        }
        item.region = NormalizeRegion(Field(entry, "region"));
        item.name = Field(entry, "name");
        item.version = Field(entry, "version");
        item.release = Field(entry, "release");
        item.minFw = Field(entry, "min_fw");
        item.coverUrl = Field(entry, "cover_url");
        item.size = ParseU64(Field(entry, "size"));
        item.kind = kind;
        item.contentId = ToUpper(Field(entry, "content_id"));
        static const char *kMetaKeys[] = {"description", "description_source", "genres",       "publisher", "developer",
                                         "release_date", "age_rating",       "age_descriptors", "star_rating", "rating_count",
                                         "players",     "features",           "screenshots",  "screenshots_large", "videos"};
        JValue meta = JValue::MakeObject();
        for (const char *key : kMetaKeys)
            if (const JValue *v = entry.Get(key))
                if (v->type != JValue::Null)
                    meta.Set(key, *v);
        if (!meta.items.empty())
            item.meta = std::make_shared<const JValue>(meta);

        // Same validity rule as FPKGi's IsValidEntry: a name and a size. (The title id is plain or empty by now: no path characters.)
        if (item.url.empty() || item.name.empty())
            continue;
        out.push_back(item);
        added++;
    }
    if (adjusted)
        LogFmt(LOG_WARN, "Catalog: %d entries had a title_id that isn't a plain id (kept, id taken from inside it or left empty)", adjusted);
    return added;
}

static std::atomic<bool> s_portalUnusable(false); // per load: don't wait on a dead/refusing portal 4 times

static bool LoadFromUrl(const std::string &url, int kind, std::vector<Item> &items)
{
    SetStatus(TF("Downloading {0}...", {KindFileName(kind)}));
    LogFmt(LOG_INFO, "Attempting to download JSON from: %s", url.c_str());
    std::string body, error;
    int64_t started = NowMs();
    long code = 0;
    LogFmt(LOG_DEBUG, "Catalog: fetching %s (portal headers: %s)", url.c_str(), PortalIsPortalUrl(url) ? "yes" : "no");
    if (!FetchContentJson(url, body, &code))
    {
        LogFmt(LOG_WARN, "Web-based loading failed for %s (%s).", KindFileName(kind), url.c_str());
        if (PortalIsPortalUrl(url) && (code == 0 || code == 401 || code == 403))
            s_portalUnusable = true;
        return false;
    }
    LogFmt(LOG_DEBUG, "Catalog: parsing %zu bytes from the web", body.size());
    int n = ParseContentJson(body, kind, items, &error);
    if (n < 0)
    {
        LogFmt(LOG_ERROR, "Web JSON for %s couldn't be parsed (%s).", KindFileName(kind), error.c_str());
        items.clear();
        return false;
    }
    LogFmt(LOG_INFO, "Loaded %d entries for %s from %s in %lld ms.", n, KindFileName(kind), url.c_str(),
           (long long)(NowMs() - started));
    return true;
}

// The JSON URL a kind is loaded from: the portal (when enabled), else CONTENT_URLS when
// populateViaWeb is on. Both may be tried, portal first.
static std::vector<std::string> SourceUrls(int kind, bool forRefresh = false)
{
    std::vector<std::string> urls;
    std::string portal = PortalEnabled() && (forRefresh || !s_portalUnusable) ? PortalJsonUrl(kind) : "";
    if (!portal.empty())
        urls.push_back(portal);
    std::string configured = ProperFormatUrl(g_config.contentUrls[kind]);
    if (g_config.populateViaWeb && IsValidUrl(configured) && configured != portal)
        urls.push_back(configured);
    return urls;
}

static void LoadKind(int kind, std::vector<Item> &out, int *fromWeb)
{
    std::string path = std::string(FPKGI_CONTENT_DIR) + KindFileName(kind);
    std::vector<Item> items;
    std::string error;

    for (auto &url : SourceUrls(kind))
    {
        if (LoadFromUrl(url, kind, items))
        {
            *fromWeb = 1;
            break;
        }
        items.clear();
    }

    if (!*fromWeb && FileExists(path))
    {
        SetStatus(TF("Reading {0}...", {KindFileName(kind)}));
        std::string text;
        if (ReadWholeFile(path, text))
        {
            int n = ParseContentJson(text, kind, items, &error);
            if (n < 0)
                LogFmt(LOG_ERROR, "Error loading %s: %s", path.c_str(), error.c_str());
            else
                LogFmt(LOG_INFO, "Loaded %d entries from %s.", n, path.c_str());
        }
    }

    // The same URL twice in one file is the same package.
    std::set<std::string> seen;
    for (auto &item : items)
        if (seen.insert(item.url).second)
            out.push_back(item);
}

bool RefreshItemUrl(const Item &item, std::string &freshUrl)
{
    std::string stable = PortalStablePath(item.url);
    for (auto &url : SourceUrls(item.kind, true))
    {
        std::string body, error;
        std::vector<Item> items;
        if (!FetchContentJson(url, body) || ParseContentJson(body, item.kind, items, &error) < 0)
            continue;

        const Item *match = nullptr;
        for (auto &candidate : items)
        {
            if (!stable.empty() && PortalStablePath(candidate.url) == stable)
            {
                match = &candidate;
                break;
            }
        }
        for (size_t i = 0; !match && i < items.size(); i++)
            if (items[i].titleId == item.titleId && items[i].name == item.name && items[i].version == item.version)
                match = &items[i];
        if (match)
        {
            freshUrl = match->url;
            LogFmt(LOG_INFO, "Refreshed link for [%s] %s.", item.titleId.c_str(), item.name.c_str());
            return true;
        }
    }
    LogFmt(LOG_WARN, "No fresh link found for [%s] %s.", item.titleId.c_str(), item.name.c_str());
    return false;
}

static void ResetCatalog()
{
    JoinThread(s_loader); // a previous load is finished (the UI only reloads from the lists)
    s_loaded = false;
    s_kindsDone = 0;
    s_portalUnusable = false;
    PortalSetStatus("");
    s_catalog = Catalog();
}

static void LoadAll()
{
    Catalog catalog;
    for (int kind = 0; kind < KIND_COUNT; kind++)
    {
        LogFmt(LOG_DEBUG, "Catalog: loading %s", KindFileName(kind));
        size_t before = catalog.items.size();
        LoadKind(kind, catalog.items, &catalog.fromWeb[kind]);
        catalog.counts[kind] = (int)(catalog.items.size() - before);
        s_kindsDone = kind + 1;
    }
    LogFmt(LOG_INFO, "Catalog: %zu entries (games %d, updates %d, DLC %d).", catalog.items.size(),
           catalog.counts[KIND_GAMES], catalog.counts[KIND_UPDATES], catalog.counts[KIND_DLC]);
    s_catalog = std::move(catalog);
    SetStatus(T("Ready"));
    s_loaded = true;
}

void StartCatalogLoad()
{
    ResetCatalog();
    bool started = StartJoinableThread(s_loader, "catalog loader", LoadAll);
    if (!started)
    {
        SetStatus(T("Couldn't start the loader thread (see log)"));
        s_loaded = true; // show the (empty) lists instead of waiting forever
    }
}

void LoadCatalogSync(void (*onStatus)())
{
    ResetCatalog();
    s_statusHook = onStatus;
    LoadAll();
    s_statusHook = nullptr;
}
