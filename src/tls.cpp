#include "tls.hpp"
#include "log.hpp"

#include <atomic>

static std::atomic<TlsPolicy (*)()> s_source(nullptr);

void TlsSetPolicySource(TlsPolicy (*source)())
{
    s_source.store(source);
}

void TlsApply(CURL *handle, const std::string &url)
{
    TlsPolicy (*source)() = s_source.load();
    TlsPolicy p = source ? source() : TlsPolicy();
    bool verify = TlsVerifies(url, p);
    curl_easy_setopt(handle, CURLOPT_SSL_VERIFYPEER, verify ? 1L : 0L);
    curl_easy_setopt(handle, CURLOPT_SSL_VERIFYHOST, verify ? 2L : 0L);
    if (!p.caFile.empty())
        curl_easy_setopt(handle, CURLOPT_CAINFO, p.caFile.c_str());
    static std::atomic<int> s_insecureLogged(0);
    if (!verify && s_insecureLogged.fetch_add(1) < 8)
        LogFmt(LOG_WARN, "TLS: certificate NOT verified for %s (catalog opted out in config.json insecureCatalogs)", UrlHost(url).c_str());
}
