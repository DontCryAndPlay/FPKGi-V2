#include "http.hpp"
#include "download.hpp"
#include "log.hpp"
#include "i18n.hpp"
#include "portal.hpp"
#include "system.hpp"
#include "tls.hpp"
#include "util.hpp"

#include <ctype.h>
#include <stdlib.h>
#include <mutex>
#include <new>
#include <curl/curl.h>
#include <sys/socket.h>

namespace
{
struct FetchContext
{
    std::string *out;
    size_t maxBytes;
    const std::atomic<bool> *cancel;
    bool overflow;
};

size_t FetchWrite(char *data, size_t size, size_t count, void *userData)
{
    FetchContext *ctx = static_cast<FetchContext *>(userData);
    size_t length = size * count;
    if (ctx->cancel && ctx->cancel->load())
        return 0;
    if (ctx->out->size() + length > ctx->maxBytes)
    {
        ctx->overflow = true;
        return 0;
    }
    ctx->out->append(data, length);
    return length;
}

// FreeBSD's SO_NOSIGPIPE. The toolchain's MSG_NOSIGNAL is Linux's 0x4000 (not FreeBSD's 0x20000),
// so curl/PolarSSL writes to a socket the server closed raise SIGPIPE, which kills the process
// without any exception handler running. main() also ignores SIGPIPE.
const int kSoNoSigpipe = 0x0800;

int NoSigpipeSocket(void *, curl_socket_t fd, curlsocktype)
{
    int one = 1;
    setsockopt(fd, SOL_SOCKET, kSoNoSigpipe, &one, sizeof(one));
    return CURL_SOCKOPT_OK;
}

// At most kMaxFetches small requests (catalog, portal, covers, self-update) at once, one curl
// handle each. They were fully serialised while malloc had no locks (see libc_locks.cpp). Waits
// poll with short sleeps (timed condition-variable waits crash on the console).
const int kMaxFetches = 4;
std::atomic<int> s_activeFetches(0);

struct FetchSlot
{
    FetchSlot()
    {
        while (true)
        {
            int n = s_activeFetches.load();
            if (n < kMaxFetches && s_activeFetches.compare_exchange_weak(n, n + 1))
                return;
            SleepMs(10);
        }
    }
    ~FetchSlot() { s_activeFetches.fetch_sub(1); }
};
std::atomic<int> s_traceFetches(4); // the first requests log every step (console crash hunt)

#define FETCH_TRACE(...)                                                                                                 \
    do                                                                                                                   \
    {                                                                                                                    \
        if (trace)                                                                                                       \
            LogFmt(LOG_DEBUG, "HttpFetch: " __VA_ARGS__);                                                                \
    } while (0)
} // namespace

namespace
{
size_t FetchHeader(char *data, size_t size, size_t count, void *userData)
{
    static_cast<std::string *>(userData)->append(data, size * count);
    return size * count;
}

// FetchSlot only when the request counts against the shared limit.
struct OptionalSlot
{
    explicit OptionalSlot(bool take) : taken(take)
    {
        if (take)
            new (buf) FetchSlot();
    }
    ~OptionalSlot()
    {
        if (taken)
            reinterpret_cast<FetchSlot *>(buf)->~FetchSlot();
    }
    bool taken;
    alignas(FetchSlot) char buf[sizeof(FetchSlot)];
};
} // namespace

bool HttpFetch(const std::string &url, std::string &out, const HttpOptions &options, long *httpCode)
{
    EnsureCurlGlobalInit();
    OptionalSlot slot(!options.ownSlot);
    bool trace = s_traceFetches.load() > 0;
    if (trace)
        s_traceFetches--;
    out.clear();

    FETCH_TRACE("curl_easy_init (%s)", url.c_str());
    CURL *handle = curl_easy_init();
    FETCH_TRACE("handle %p", (void *)handle);
    if (!handle)
        return false;

    std::string userAgent = options.userAgent.empty() ? "UnityOrbisBridge | FW: " + std::string(GetFWVersion()) : options.userAgent;
    FetchContext ctx = {&out, options.maxBytes, options.cancel, false};

    struct curl_slist *headerList = nullptr;
    for (auto &h : options.headers)
        headerList = curl_slist_append(headerList, h.c_str());
    FETCH_TRACE("%zu headers appended (list %p), UA \"%s\"", options.headers.size(), (void *)headerList, userAgent.c_str());

    // Same options as the plugin's http.cpp (DownloadAsBytes), plus certificate checks (tls.hpp), redirects, an overall timeout,
    // the error body for the portal and SO_NOSIGPIPE. CURLOPT_NOSIGNAL: without it curl times out
    // DNS with alarm()/SIGALRM and siglongjmp, which is process-wide and breaks with several
    // threads fetching at once (SIGPIPE is already ignored and SO_NOSIGPIPE is set).
    curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
    TlsApply(handle, url);
    curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(handle, CURLOPT_USERAGENT, userAgent.c_str());
    if (headerList)
        curl_easy_setopt(handle, CURLOPT_HTTPHEADER, headerList);
    curl_easy_setopt(handle, CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2);
    curl_easy_setopt(handle, CURLOPT_USE_SSL, CURLUSESSL_TRY);
    curl_easy_setopt(handle, CURLOPT_FAILONERROR, options.keepErrorBody ? 0L : 1L);
    curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(handle, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(handle, CURLOPT_TIMEOUT, options.timeoutSec);
    curl_easy_setopt(handle, CURLOPT_SOCKOPTFUNCTION, NoSigpipeSocket);
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, FetchWrite);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, &ctx);
    if (options.headersOut)
    {
        options.headersOut->clear();
        curl_easy_setopt(handle, CURLOPT_HEADERFUNCTION, FetchHeader);
        curl_easy_setopt(handle, CURLOPT_HEADERDATA, options.headersOut);
    }
    FETCH_TRACE("options set, curl_easy_perform...");

    CURLcode rc = curl_easy_perform(handle);
    FETCH_TRACE("curl_easy_perform returned %d (%s), %zu bytes", (int)rc, curl_easy_strerror(rc), out.size());
    long code = 0;
    curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(handle);
    if (headerList)
        curl_slist_free_all(headerList);
    FETCH_TRACE("cleanup done, HTTP %ld", code);

    if (httpCode)
        *httpCode = code;

    bool cancelled = options.cancel && options.cancel->load();
    bool ok = rc == CURLE_OK && code >= 200 && code < 300 && !cancelled;
    if (!ok && !cancelled)
        LogFmt(LOG_WARN, "HTTP GET %s failed: HTTP %ld, %s%s", url.c_str(), code, curl_easy_strerror(rc),
               ctx.overflow ? " (response too large)" : "");
    else if (ok && trace)
        LogFmt(LOG_DEBUG, "HTTP GET %s ok: %zu bytes", url.c_str(), out.size());
    if (!ok && !options.keepErrorBody)
        out.clear();
    return ok;
}

bool HttpFetch(const std::string &url, std::string &out, const std::atomic<bool> *cancel, long timeoutSec,
               size_t maxBytes, long *httpCode)
{
    HttpOptions options;
    options.cancel = cancel;
    options.timeoutSec = timeoutSec;
    options.maxBytes = maxBytes;
    return HttpFetch(url, out, options, httpCode);
}

bool FetchContentJson(const std::string &url, std::string &out, long *httpCode)
{
    HttpOptions options;
    options.timeoutSec = 90;
    bool portal = PortalIsPortalUrl(url);
    if (portal)
    {
        // Diagnostic, once: the same URL with only the User-Agent first (as the plugin asked), so a
        // crash can be told apart from the portal headers. Its answer (403 most likely) is ignored.
        static std::atomic<bool> probed(false);
        if (!probed.exchange(true))
        {
            LogFmt(LOG_INFO, "Portal probe without custom headers: %s", url.c_str());
            HttpOptions plain;
            plain.timeoutSec = 30;
            plain.keepErrorBody = true;
            std::string ignored;
            long probeCode = 0;
            HttpFetch(url, ignored, plain, &probeCode);
            LogFmt(LOG_INFO, "Portal probe done: HTTP %ld, now with the portal headers.", probeCode);
        }
        options.headers = PortalHeaders();
        options.userAgent = PortalUserAgent();
        options.keepErrorBody = true;
    }

    long code = 0;
    bool ok = HttpFetch(url, out, options, &code);
    if (httpCode)
        *httpCode = code;

    if (portal)
    {
        if (ok)
            PortalSetStatus("");
        else if (code >= 400)
        {
            std::string message = PortalErrorMessage(code, out);
            PortalSetStatus(message);
            LogFmt(LOG_ERROR, "%s (HTTP %ld, %s)", message.c_str(), code, url.c_str());
        }
        else
            PortalSetStatus(T("Portal not reachable; using local lists"));
        if (!ok)
            out.clear();
    }
    return ok;
}

std::string ProperFormatUrl(const std::string &url)
{
    std::string u = Trim(url);
    if (u.empty())
        return u;
    if (u.find("://") == std::string::npos)
        u = "http://" + u;
    return u;
}

bool IsValidUrl(const std::string &url)
{
    return (StartsWith(url, "http://") || StartsWith(url, "https://")) && url.size() > 10;
}

std::string UrlDecode(const std::string &s)
{
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++)
    {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2]))
        {
            out += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        }
        else
            out += s[i];
    }
    return out;
}
