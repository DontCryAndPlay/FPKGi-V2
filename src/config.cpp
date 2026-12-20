#include "config.hpp"
#include <stdlib.h>
#include "log.hpp"
#include "util.hpp"

Config g_config;

static const char *kUrlKeys[KIND_COUNT] = {"ps1", "ps2", "psp", "ps5", "games", "apps",
                                           "updates", "dlc", "demos", "homebrew", "emulators", "themes"};
// Spelling FPKGi's SaveConfiguration writes (keys are read case-insensitively anyway).
static const char *kUrlKeysWritten[KIND_COUNT] = {"PS1", "PS2", "PSP", "PS5", "games", "apps",
                                                  "updates", "DLC", "demos", "homebrew", "emulators", "themes"};
static const char *kFileNames[KIND_COUNT] = {"PS1.json", "PS2.json", "PSP.json", "PS5.json", "GAMES.json",
                                             "APPS.json", "UPDATES.json", "DLC.json", "DEMOS.json",
                                             "HOMEBREW.json", "EMULATORS.json", "THEMES.json"};

const char *KindUrlKey(int kind)
{
    return kind >= 0 && kind < KIND_COUNT ? kUrlKeys[kind] : "";
}

const char *KindFileName(int kind)
{
    return kind >= 0 && kind < KIND_COUNT ? kFileNames[kind] : "";
}

static std::string NormalizePath(std::string path)
{
    // Same fix-ups as FPKGi: "/data/..." inside the sandbox is "/user/data/...".
    if (path.find("/data/") != std::string::npos && !StartsWith(path, "/user/"))
        path = "/user/" + path.substr(path[0] == '/' ? 1 : 0);
    if (path.empty() || path.back() != '/')
        path += '/';
    return path;
}

static bool GetBool(const JValue *section, const char *key, bool def)
{
    if (!section)
        return def;
    const JValue *v = section->Get(key);
    return v ? v->AsBool(def) : def;
}

static std::string GetString(const JValue *section, const char *key, const std::string &def)
{
    if (!section)
        return def;
    const JValue *v = section->Get(key);
    if (!v || v->type == JValue::Null)
        return def;
    return v->Str(def);
}

void LoadConfig()
{
    Config cfg;
    cfg.regions = {"Asia", "Europe", "Japan", "USA"};

    MkdirP(FPKGI_DIR);
    MkdirP(FPKGI_CONTENT_DIR);

    std::string text;
    if (!ReadWholeFile(FPKGI_CONFIG, text))
    {
        LogFmt(LOG_INFO, "Creating JSON file: config.json");
        g_config = cfg;
        g_config.doc = JValue::MakeObject();
        SaveConfig();
        MkdirP(g_config.downloadPath);
        return;
    }

    std::string error;
    JValue doc;
    if (!JsonParse(text.data(), text.size(), doc, &error) || !doc.IsObject())
    {
        LogFmt(LOG_ERROR, "config.json is not valid JSON (%s); using defaults and leaving the file untouched.", error.c_str());
        g_config = cfg;
        g_config.doc = JValue(); // marks "don't overwrite a file we couldn't read"
        MkdirP(g_config.downloadPath);
        return;
    }

    const JValue *filtering = doc.Get("filtering");
    if (filtering)
    {
        cfg.content = ToLower(GetString(filtering, "content", "all"));
        const JValue *sort = filtering->Get("sort");
        if (sort)
        {
            cfg.sortType = ToLower(GetString(sort, "type", "size"));
            cfg.ascending = GetBool(sort, "ascending", true);
        }
        const JValue *regions = filtering->Get("regions");
        cfg.regions.clear();
        if (regions && regions->IsArray())
            for (auto &r : regions->items)
                if (r.type == JValue::String)
                    cfg.regions.push_back(r.s);
    }

    const JValue *prefs = doc.Get("preferences");
    const JValue *downloads = prefs ? prefs->Get("downloads") : nullptr;
    const JValue *app = prefs ? prefs->Get("application") : nullptr;
    const JValue *urls = prefs ? prefs->Get("content_urls") : nullptr;

    cfg.directDownload = GetBool(downloads, "directDownload", true);
    cfg.downloadPath = NormalizePath(GetString(downloads, "downloadPath", cfg.downloadPath));
    cfg.installAfter = GetBool(downloads, "installAfter", true);
    cfg.deleteAfter = GetBool(downloads, "deleteAfter", true); // V2 default: free the space once installed
    cfg.cleanupAfter = GetBool(downloads, "cleanupAfter", true);
    cfg.deleteOnCancel = GetBool(downloads, "deleteOnCancel", false);
    cfg.installViaAppInst = ToLower(GetString(downloads, "installMethod", "bgft")) == "appinst";
    cfg.populateViaWeb = GetBool(app, "populateViaWeb", false);
    cfg.hideInstalled = GetBool(app, "hideInstalled", false);
    cfg.usePortal = GetBool(app, "usePortal", true);
    cfg.portalHost = Trim(GetString(app, "portalHost", ""));
    cfg.enableUpdates = GetBool(app, "enableUpdates", true);
    cfg.debugLog = GetBool(app, "debugLog", false);
    cfg.selfUpdate = GetBool(app, "selfUpdate", false);
    cfg.updateUrl = Trim(GetString(app, "updateUrl", ""));
    cfg.metadataUrl = Trim(GetString(app, "metadataUrl", ""));
    cfg.insecureCatalogs.clear();
    if (const JValue *insecure = app ? app->Get("insecureCatalogs") : nullptr)
        if (insecure->IsArray())
            for (auto &k : insecure->items)
                if (k.type == JValue::String)
                    cfg.insecureCatalogs.push_back(ToLower(Trim(k.s)));
    cfg.storeMetadata = GetBool(app, "storeMetadata", true);
    cfg.uiSounds = GetBool(app, "uiSounds", true);
    {
        const JValue *v = app ? app->Get("uiSoundsVolume") : nullptr;
        int vol = v && v->type != JValue::Null ? atoi(v->Str("60").c_str()) : 60;
        cfg.uiSoundsVolume = vol < 0 ? 0 : vol > 100 ? 100 : vol;
    }
    cfg.uiStyle = ToLower(GetString(app, "uiStyle", "classic"));
    cfg.welcomeShown = GetBool(app, "welcomeShown", false);
    cfg.language = Trim(GetString(app, "language", "auto"));
    if (cfg.language.empty())
        cfg.language = "auto";
    if (cfg.uiStyle != "ps4" && cfg.uiStyle != "ps5")
        cfg.uiStyle = "classic";
    cfg.renderer = ToLower(GetString(app, "renderer", "gpu")) == "cpu" ? "cpu" : "gpu";

    for (int k = 0; k < KIND_COUNT; k++)
        cfg.contentUrls[k] = Trim(GetString(urls, kUrlKeys[k], ""));

    cfg.doc = doc;
    g_config = cfg;
    MkdirP(g_config.downloadPath);

    LogFmt(LOG_INFO, "Config: directDownload=%d installAfter=%d deleteAfter=%d cleanupAfter=%d populateViaWeb=%d hideInstalled=%d path=%s",
           cfg.directDownload, cfg.installAfter, cfg.deleteAfter, cfg.cleanupAfter, cfg.populateViaWeb, cfg.hideInstalled,
           cfg.downloadPath.c_str());
}

bool SaveConfig()
{
    Config &cfg = g_config;
    if (cfg.doc.type != JValue::Object)
    {
        LogFmt(LOG_WARN, "Not saving config.json: the file on disk couldn't be parsed.");
        return false;
    }

    JValue &doc = cfg.doc;
    JValue &filtering = doc.Child("FILTERING");
    filtering.Set("CONTENT", JValue::MakeString(cfg.content));
    JValue &sort = filtering.Child("SORT");
    sort.Set("type", JValue::MakeString(cfg.sortType));
    sort.Set("ascending", JValue::MakeBool(cfg.ascending));
    JValue regions = JValue::MakeArray();
    for (auto &r : cfg.regions)
        regions.items.push_back(JValue::MakeString(r));
    filtering.Set("REGIONS", regions);

    JValue &prefs = doc.Child("PREFERENCES");
    JValue &downloads = prefs.Child("DOWNLOADS");
    downloads.Set("directDownload", JValue::MakeBool(cfg.directDownload));
    downloads.Set("downloadPath", JValue::MakeString(cfg.downloadPath));
    downloads.Set("installAfter", JValue::MakeBool(cfg.installAfter));
    downloads.Set("deleteAfter", JValue::MakeBool(cfg.deleteAfter));
    downloads.Set("cleanupAfter", JValue::MakeBool(cfg.cleanupAfter));
    downloads.Set("deleteOnCancel", JValue::MakeBool(cfg.deleteOnCancel));
    downloads.Set("installMethod", JValue::MakeString(cfg.installViaAppInst ? "appinst" : "bgft"));

    JValue &app = prefs.Child("APPLICATION");
    if (!app.Get("background_uri"))
        app.Set("background_uri", JValue::MakeNull());
    if (!app.Get("backgroundMusic"))
        app.Set("backgroundMusic", JValue::MakeBool(true));
    app.Set("populateViaWeb", JValue::MakeBool(cfg.populateViaWeb));
    if (!app.Get("enableUpdates"))
        app.Set("enableUpdates", JValue::MakeBool(true));
    app.Set("hideInstalled", JValue::MakeBool(cfg.hideInstalled));
    app.Set("usePortal", JValue::MakeBool(cfg.usePortal));
    app.Set("portalHost", JValue::MakeString(cfg.portalHost));
    app.Set("uiStyle", JValue::MakeString(cfg.uiStyle));
    app.Set("welcomeShown", JValue::MakeBool(cfg.welcomeShown));
    app.Set("language", JValue::MakeString(cfg.language));
    app.Set("renderer", JValue::MakeString(cfg.renderer));
    app.Set("debugLog", JValue::MakeBool(cfg.debugLog));
    app.Set("selfUpdate", JValue::MakeBool(cfg.selfUpdate));
    app.Set("storeMetadata", JValue::MakeBool(cfg.storeMetadata));
    app.Set("uiSounds", JValue::MakeBool(cfg.uiSounds));
    {
        JValue vol;
        vol.type = JValue::Number;
        vol.s = std::to_string(cfg.uiSoundsVolume);
        app.Set("uiSoundsVolume", vol);
    }
    if (!app.Get("metadataUrl") || !cfg.metadataUrl.empty())
        app.Set("metadataUrl", cfg.metadataUrl.empty() ? JValue::MakeNull() : JValue::MakeString(cfg.metadataUrl));
    if (!app.Get("updateUrl") || !cfg.updateUrl.empty())
        app.Set("updateUrl", cfg.updateUrl.empty() ? JValue::MakeNull() : JValue::MakeString(cfg.updateUrl));

    JValue &urls = prefs.Child("CONTENT_URLS");
    for (int k = 0; k < KIND_COUNT; k++)
        urls.Set(kUrlKeysWritten[k], cfg.contentUrls[k].empty() ? JValue::MakeNull() : JValue::MakeString(cfg.contentUrls[k]));

    bool ok = WriteWholeFile(FPKGI_CONFIG, JsonWrite(doc, true));
    LogFmt(ok ? LOG_DEBUG : LOG_ERROR, ok ? "Saved config.json." : "Failed to write config.json.");
    return ok;
}
