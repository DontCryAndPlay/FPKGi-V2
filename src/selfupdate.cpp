#include "selfupdate.hpp"
#include "json.hpp"
#include "updates_eval.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <polarssl/pk.h>
#include <polarssl/sha256.h>

#ifndef SELFUPDATE_NO_RUNTIME
#include "config.hpp"
#include "http.hpp"
#include "log.hpp"
#include "util.hpp"
#include <atomic>
#include <mutex>
#include "threads.hpp"
#endif

// Public half of the DontCryAndPlay update signing key (ECDSA P-256). The private key is NOT
// in this repository.
static const char *kUpdatePublicKey =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEpbTL3jGRjUTM9+7siyZMfreMWeBK\n"
    "gKLNUDJ5DqSGMpu9sp00b5bE7F+Z3HeqHgxgPqm0Jwx2jU0iPf7vzAtPmg==\n"
    "-----END PUBLIC KEY-----\n";

std::string ManifestPayload(const UpdateManifest &m)
{
    return "FPKGi-V2-update\n" + m.version + "\n" + m.url + "\n" + m.sha256Hex + "\n" + std::to_string((unsigned long long)m.size) + "\n" +
           m.notes + "\n";
}

static bool Base64Decode(const std::string &in, std::string &out)
{
    out.clear();
    unsigned value = 0;
    int bits = 0;
    for (char c : in)
    {
        int d;
        if (c >= 'A' && c <= 'Z')
            d = c - 'A';
        else if (c >= 'a' && c <= 'z')
            d = c - 'a' + 26;
        else if (c >= '0' && c <= '9')
            d = c - '0' + 52;
        else if (c == '+' || c == '-')
            d = 62;
        else if (c == '/' || c == '_')
            d = 63;
        else if (c == '=' || c == '\n' || c == '\r' || c == ' ')
            continue;
        else
            return false;
        value = (value << 6) | (unsigned)d;
        bits += 6;
        if (bits >= 8)
        {
            bits -= 8;
            out += (char)((value >> bits) & 0xFF);
        }
    }
    return !out.empty();
}

static bool IsHex64(const std::string &s)
{
    if (s.size() != 64)
        return false;
    for (char c : s)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    return true;
}

bool VerifyManifest(const std::string &json, UpdateManifest &out, std::string &error, const char *publicKeyPem)
{
    JValue doc;
    if (!JsonParse(json.data(), json.size(), doc, &error) || !doc.IsObject())
    {
        if (error.empty())
            error = "manifest is not a JSON object";
        return false;
    }

    UpdateManifest m;
    const JValue *v;
    if ((v = doc.Get("version")))
        m.version = v->Str();
    if ((v = doc.Get("pkg_url")))
        m.url = v->Str();
    if ((v = doc.Get("sha256")))
        m.sha256Hex = v->Str();
    if ((v = doc.Get("size")))
        m.size = strtoull(v->Str().c_str(), nullptr, 10);
    if ((v = doc.Get("notes")))
        m.notes = v->Str();
    std::string signature = (v = doc.Get("signature")) ? v->Str() : "";

    // Every field before the notes is one line of the signed text; the notes are the rest, so the text means one manifest only.
    if (VersionKey(m.version) < 0 || m.url.compare(0, 4, "http") != 0 || !IsHex64(m.sha256Hex) || m.size == 0 ||
        m.version.find('\n') != std::string::npos || m.url.find('\n') != std::string::npos)
    {
        error = "manifest fields missing or malformed";
        return false;
    }

    std::string sig;
    if (!Base64Decode(signature, sig))
    {
        error = "signature missing or not base64";
        return false;
    }

    std::string payload = ManifestPayload(m);
    unsigned char hash[32];
    sha256((const unsigned char *)payload.data(), payload.size(), hash, 0);

    const char *pem = publicKeyPem ? publicKeyPem : kUpdatePublicKey;
    pk_context pk;
    pk_init(&pk);
    int ret = pk_parse_public_key(&pk, (const unsigned char *)pem, strlen(pem) + 1);
    if (ret == 0 && !pk_can_do(&pk, POLARSSL_PK_ECKEY))
        ret = -1;
    if (ret != 0)
    {
        pk_free(&pk);
        char buf[64];
        snprintf(buf, sizeof(buf), "bad embedded public key (-0x%04X)", (unsigned)-ret);
        error = buf;
        return false;
    }
    ret = pk_verify(&pk, POLARSSL_MD_SHA256, hash, sizeof(hash), (const unsigned char *)sig.data(), sig.size());
    pk_free(&pk);
    if (ret != 0)
    {
        char buf[64];
        snprintf(buf, sizeof(buf), "signature does not verify (-0x%04X)", (unsigned)-ret);
        error = buf;
        return false;
    }
    out = m;
    return true;
}

bool Sha256File(const std::string &path, std::string &hexOut)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    sha256_context ctx;
    sha256_init(&ctx);
    sha256_starts(&ctx, 0);
    static unsigned char buf[1 << 20];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
        sha256_update(&ctx, buf, n);
    bool ok = !ferror(f);
    fclose(f);
    unsigned char hash[32];
    sha256_finish(&ctx, hash);
    sha256_free(&ctx);
    static const char *digits = "0123456789abcdef";
    hexOut.clear();
    for (int i = 0; i < 32; i++)
    {
        hexOut += digits[hash[i] >> 4];
        hexOut += digits[hash[i] & 0xF];
    }
    return ok;
}

#ifndef SELFUPDATE_NO_RUNTIME
static std::mutex s_mutex;
static bool s_done = false;
static bool s_available = false;
static UpdateManifest s_manifest;
static std::string s_message;
static std::atomic<bool> s_running(false);

std::string SelfUpdateUrl()
{
    std::string url = Trim(g_config.updateUrl);
    return url.empty() ? std::string(SELF_UPDATE_DEFAULT_URL) : ProperFormatUrl(url);
}

void StartSelfUpdateCheck(bool manual)
{
    std::string url = SelfUpdateUrl();
    if (!manual && (!g_config.selfUpdate || !g_config.enableUpdates))
        return;
    if (!IsValidUrl(url))
    {
        // An updateUrl that isn't a URL: nothing to check; silent unless asked by hand.
        if (manual)
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_done = true;
            s_available = false;
            s_message = "Update check failed (HTTP 0)";
        }
        LogFmt(LOG_WARN, "Self-update: updateUrl \"%s\" is not a URL.", url.c_str());
        return;
    }
    if (s_running.exchange(true))
        return;

    bool started = StartThread("self-update check", [url]() {
        std::string body, error, message;
        UpdateManifest m;
        bool available = false;
        long code = 0;
        if (!HttpFetch(url, body, nullptr, 30, 64 * 1024, &code))
            message = "Update check failed (HTTP " + std::to_string(code) + ")";
        else if (!VerifyManifest(body, m, error))
        {
            message = "Update manifest rejected: " + error;
            LogFmt(LOG_ERROR, "Self-update: %s (%s)", message.c_str(), url.c_str());
        }
        else if (VersionKey(m.version) <= VersionKey(SELF_VERSION))
            message = "FPKGi V2 is up to date (" SELF_VERSION ")";
        else
        {
            available = true;
            message = "FPKGi V2 " + m.version + " is available";
            LogFmt(LOG_INFO, "Self-update: signed manifest OK, version %s, %s, sha256 %s", m.version.c_str(),
                   m.url.c_str(), m.sha256Hex.c_str());
        }
        std::lock_guard<std::mutex> lock(s_mutex);
        s_done = true;
        s_available = available;
        s_manifest = m;
        s_message = message;
        s_running = false;
    });
    if (!started)
        s_running = false;
}

bool SelfUpdateTake(UpdateManifest &out, std::string &message)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!s_done)
        return false;
    s_done = false;
    message = s_message;
    if (s_available)
        out = s_manifest;
    else
        out = UpdateManifest();
    return true;
}
#endif
