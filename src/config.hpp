#pragma once

#include <string>
#include <vector>
#include "json.hpp"

#ifndef FPKGI_DIR
#define FPKGI_DIR "/user/data/FPKGi/"
#endif
#define FPKGI_CONFIG FPKGI_DIR "config.json"
#define FPKGI_CONTENT_DIR FPKGI_DIR "ContentJSONs/"

// Same keys as FPKGi's ContentType / CONTENT_URLS.
enum ContentKind
{
    KIND_PS1,
    KIND_PS2,
    KIND_PSP,
    KIND_PS5,
    KIND_GAMES,
    KIND_APPS,
    KIND_UPDATES,
    KIND_DLC,
    KIND_DEMOS,
    KIND_HOMEBREW,
    KIND_EMULATORS,
    KIND_THEMES,
    KIND_COUNT
};

const char *KindUrlKey(int kind);  // "ps1", "games", "dlc"... (config CONTENT_URLS keys)
const char *KindFileName(int kind); // "PS1.json", "GAMES.json"...

struct Config
{
    // FILTERING
    std::string content = "all";
    std::string sortType = "name";
    bool ascending = true;
    std::vector<std::string> regions; // "Asia", "Europe", "Japan", "USA"

    // PREFERENCES.DOWNLOADS
    bool directDownload = true;
    std::string downloadPath = "/user/data/FPKGi/Downloads/";
    bool installAfter = true;
    bool deleteAfter = true;
    bool cleanupAfter = true; // delete BGFT's working files (/user/download/<id>/download0.dat) once an install is confirmed
    bool deleteOnCancel = false;
    bool installViaAppInst = false; // V2 only ("installMethod": "appinst" | "bgft"); BGFT is the fallback

    // PREFERENCES.APPLICATION
    bool populateViaWeb = false;
    bool hideInstalled = false;
    std::string uiStyle = "classic"; // V2 only: classic | ps4 | ps5
    std::string language = "auto";   // V2 only: "auto" (system language) or a code from assets/lang
    std::string renderer = "gpu";    // V2 only: gpu (Piglet/GLES2, default) | cpu; read at start
    bool welcomeShown = false;       // V2 only: the first-run help was closed
    bool usePortal = true;
    std::string portalHost; // V2 only: PKG portal host name; "" = no portal (and the setting is hidden)
    bool enableUpdates = true;  // FPKGi key
    bool debugLog = false;      // V2 only: write the log file (Settings "Debug mode")
    bool selfUpdate = false;    // V2 only: check updateUrl for a signed V2 update at start
    std::string metadataUrl;    // V2 only: base URL of the game metadata DB (<base>/<TITLE_ID>.json), "" = off
    bool storeMetadata = true;  // V2 only: details page info from the PlayStation Store
    bool uiSounds = true;       // V2 only: Settings "UI sounds" (uisound.hpp)
    int uiSoundsVolume = 60;    // V2 only: 0..100
    std::string updateUrl;      // V2 only: URL of the signed manifest (default null) // V2 only: games/updates/dlc/apps lists from the PKG portal (falls back to CONTENT_URLS / local)

    std::string contentUrls[KIND_COUNT];
    // V2 only: APPLICATION.insecureCatalogs, CONTENT_URLS keys ("games", "dlc"...) whose host's certificate isn't verified (a self-signed
    // catalog server; tls_policy.hpp). Empty by default; never applies to the portal host, GitHub or the update URL.
    std::vector<std::string> insecureCatalogs;

    JValue doc; // the whole file, so keys FPKGi writes and V2 doesn't use survive a save
};

extern Config g_config;

void LoadConfig();
bool SaveConfig();
