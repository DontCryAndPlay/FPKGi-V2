#include "portal.hpp"
#include "config.hpp"
#include "json.hpp"
#include "log.hpp"
#include "i18n.hpp"
#include "system.hpp"
#include "util.hpp"

#include <fcntl.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <mutex>

#include <orbis/libkernel.h>
#include <polarssl/sha256.h>

#define APP_VERSION_STR "2.00"

static std::mutex s_mutex;
static std::string s_deviceId;
static std::string s_keyHex;
static std::string s_status;
static bool s_inited = false;

static std::string ToHex(const unsigned char *data, size_t len)
{
    static const char *digits = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < len; i++)
    {
        out += digits[data[i] >> 4];
        out += digits[data[i] & 0xF];
    }
    return out;
}

static bool ReadKey(const char *path, unsigned char key[32])
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    size_t n = fread(key, 1, 32, f);
    fclose(f);
    return n == 32;
}

static bool RandomBytes(unsigned char *out, size_t len)
{
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0)
        fd = open("/dev/random", O_RDONLY);
    if (fd < 0)
        return false;
    size_t got = 0;
    while (got < len)
    {
        ssize_t n = read(fd, out + got, len - got);
        if (n <= 0)
            break;
        got += (size_t)n;
    }
    close(fd);
    return got == len;
}

void PortalInit()
{
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_inited)
        return;
    s_inited = true;

    // Device id: HMAC-SHA256("FPKGi-device-v1", OpenPSID), first 16 bytes as hex.
    unsigned char psid[16];
    memset(psid, 0, sizeof(psid));
    int ret = sceKernelGetOpenPsIdForSystem(psid);
    bool psidOk = ret == 0;
    for (int i = 0; psidOk && i < 16 && psid[i] == 0; i++)
        if (i == 15)
            psidOk = false; // all zeros: not a real id
    if (psidOk)
    {
        static const char *hmacKey = "FPKGi-device-v1";
        unsigned char mac[32];
        sha256_hmac((const unsigned char *)hmacKey, strlen(hmacKey), psid, sizeof(psid), mac, 0);
        s_deviceId = ToHex(mac, 16);
        LogFmt(LOG_INFO, "Portal device id: %s", s_deviceId.c_str());
    }
    else
        LogFmt(LOG_ERROR, "sceKernelGetOpenPsIdForSystem: 0x%08X; the portal will see no device id.", (unsigned)ret);

    // Device key: 32 random bytes, created once.
    const char *paths[] = {"/data/FPKGi/device.key", "/user/data/FPKGi/device.key"};
    unsigned char key[32];
    bool have = false;
    for (const char *p : paths)
        if (ReadKey(p, key))
        {
            have = true;
            break;
        }
    if (!have)
    {
        if (!RandomBytes(key, sizeof(key)))
        {
            // No random device: derive something unique enough from time and the PSID.
            LogFmt(LOG_WARN, "/dev/urandom unavailable, deriving the device key from time + PSID.");
            unsigned char seed[16 + 16];
            memcpy(seed, psid, 16);
            int64_t t1 = NowMs();
            uint64_t t2 = (uint64_t)time(nullptr) ^ ((uint64_t)(uintptr_t)&seed << 13);
            memcpy(seed + 16, &t1, 8);
            memcpy(seed + 24, &t2, 8);
            sha256(seed, sizeof(seed), key, 0);
        }
        for (const char *p : paths)
        {
            std::string dir(p);
            MkdirP(dir.substr(0, dir.rfind('/') + 1));
            FILE *f = fopen(p, "wb");
            if (!f)
                continue;
            bool ok = fwrite(key, 1, sizeof(key), f) == sizeof(key);
            ok = fclose(f) == 0 && ok;
            LogFmt(ok ? LOG_INFO : LOG_ERROR, "Created portal device key %s", p);
            if (ok)
                break;
        }
    }
    s_keyHex = ToHex(key, sizeof(key));
}

static std::string HostOf(const std::string &url)
{
    size_t scheme = url.find("://");
    size_t start = scheme == std::string::npos ? 0 : scheme + 3;
    size_t end = url.find_first_of("/:?#", start);
    std::string host = url.substr(start, end == std::string::npos ? std::string::npos : end - start);
    size_t at = host.find('@');
    if (at != std::string::npos)
        host = host.substr(at + 1);
    return ToLower(host);
}

std::string PortalHost()
{
    std::string host = HostOf(g_config.portalHost.find("://") == std::string::npos ? "https://" + g_config.portalHost
                                                                                     : g_config.portalHost);
    size_t colon = host.find(':');
    if (colon != std::string::npos)
        host = host.substr(0, colon);
    return host;
}

bool PortalEnabled()
{
    return g_config.usePortal && !PortalHost().empty();
}

bool PortalIsPortalUrl(const std::string &url)
{
    std::string host = PortalHost();
    return !host.empty() && HostOf(url) == host;
}

std::string PortalJsonUrl(int kind)
{
    const char *name = nullptr;
    switch (kind)
    {
    case KIND_GAMES: name = "games"; break;
    case KIND_UPDATES: name = "updates"; break;
    case KIND_DLC: name = "dlc"; break;
    case KIND_APPS: name = "apps"; break;
    default: return "";
    }
    std::string host = PortalHost();
    if (host.empty())
        return "";
    return "https://" + host + "/c/" + name + ".json";
}

std::string PortalUserAgent()
{
    char buf[64];
    snprintf(buf, sizeof(buf), "FPKGi/" APP_VERSION_STR " (FW %.2f)", GetFWNumber());
    return buf;
}

std::vector<std::string> PortalHeaders()
{
    PortalInit();
    std::lock_guard<std::mutex> lock(s_mutex);
    std::vector<std::string> headers;
    if (!s_deviceId.empty())
        headers.push_back("X-FPKGi-Device: " + s_deviceId);
    if (!s_keyHex.empty())
        headers.push_back("X-FPKGi-Key: " + s_keyHex);
    return headers;
}

std::string PortalDeviceId()
{
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_deviceId;
}

static uint32_t Fnv1a32(const std::string &text)
{
    uint32_t h = 0x811C9DC5u;
    for (unsigned char c : text)
    {
        h ^= c;
        h *= 0x01000193u;
    }
    return h;
}

std::string PortalErrorMessage(long httpCode, const std::string &body)
{
    std::string error, device;
    JValue doc;
    if (JsonParse(body.data(), body.size(), doc, nullptr) && doc.IsObject())
    {
        if (const JValue *e = doc.Get("error"))
            error = e->Str();
        if (const JValue *d = doc.Get("device"))
            device = d->Str();
    }
    std::string suffix = device.empty() ? "" : ": " + device;

    // Error tokens: the English ones, and the portal's older tokens matched by FNV-1a hash.
    uint32_t h = Fnv1a32(error);
    if (error == "missing_identification" || h == 0xAC5E23BBu)
        return T("Portal: this console sent no identification");
    if (error == "pending" || h == 0xB6D239ABu)
        return T("Portal: console pending approval") + suffix;
    if (error == "revoked" || h == 0x7790AF98u)
        return T("Portal: this console has been revoked") + suffix;
    if (error == "key_mismatch" || h == 0x33870B89u)
        return T("Portal: new key pending acceptance in the panel") + suffix;
    if (error == "invalid_link" || h == 0xEBCFC6D1u)
        return T("Portal: download link expired or revoked");
    if (!error.empty())
        return TF("Portal error: {0}", {error}) + suffix;
    char buf[64];
    snprintf(buf, sizeof(buf), "Portal: HTTP %ld", httpCode);
    return buf;
}

void PortalSetStatus(const std::string &text)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    s_status = text;
}

std::string PortalStatus()
{
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_status;
}

std::string PortalStablePath(const std::string &url)
{
    size_t pos = url.find("/c/d/");
    if (pos == std::string::npos)
        return "";
    pos += 5;
    // skip <device>/<expiry>/<signature>/
    for (int i = 0; i < 3; i++)
    {
        pos = url.find('/', pos);
        if (pos == std::string::npos)
            return "";
        pos++;
    }
    size_t q = url.find('?', pos);
    return url.substr(pos, q == std::string::npos ? std::string::npos : q - pos);
}
