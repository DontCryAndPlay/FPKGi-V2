#pragma once

#include <atomic>
#include <string>

#include <vector>

struct HttpOptions
{
    long timeoutSec = 60;
    size_t maxBytes = 64 * 1024 * 1024;     // guards against huge responses
    const std::atomic<bool> *cancel = nullptr;
    std::vector<std::string> headers;        // extra "Name: value" lines
    std::string userAgent;                   // "" = the plugin's "UnityOrbisBridge | FW: x"
    bool keepErrorBody = false;              // keep the body of 4xx/5xx answers (portal errors)
    bool ownSlot = false;                    // not counted in the 4 shared fetch slots (the trailer reader)
    std::string *headersOut = nullptr;       // the response's header lines, when set
};

// GET url into memory. Returns true on HTTP 2xx.
bool HttpFetch(const std::string &url, std::string &out, const HttpOptions &options, long *httpCode = nullptr);
bool HttpFetch(const std::string &url, std::string &out, const std::atomic<bool> *cancel = nullptr,
               long timeoutSec = 60, size_t maxBytes = 64 * 1024 * 1024, long *httpCode = nullptr);

// Content JSON request: adds the portal headers/User-Agent when url is on the portal and records
// a portal error message (403 {"error":..}) in PortalStatus().
bool FetchContentJson(const std::string &url, std::string &out, long *httpCode = nullptr);

// FPKGi's URL.ProperFormatUrl: trims and adds "http://" when the scheme is missing.
std::string ProperFormatUrl(const std::string &url);
bool IsValidUrl(const std::string &url);
std::string UrlDecode(const std::string &s);
