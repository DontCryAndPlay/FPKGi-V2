#pragma once

#include <string>
#include <vector>

// Which HTTPS requests verify the server's certificate (tls.cpp; header-only so the host test needs no curl). Every request does, with
// the CA bundle shipped in the package, except to a host the owner opted out of: the hosts of the catalogs listed in config.json
// "insecureCatalogs" (self-signed catalog servers). Never for a protected host: the PKG portal, GitHub and the update URL.
struct TlsPolicy
{
    std::string caFile;                     // PEM bundle for CURLOPT_CAINFO; "" = curl's default
    std::vector<std::string> protectedHosts; // always verified; ".example.com" also covers its subdomains
    std::vector<std::string> insecureHosts;  // not verified (unless protected)
};

// Lower-case host of a URL ("" if there is none): no scheme, user info, port or brackets.
inline std::string UrlHost(const std::string &url)
{
    size_t at = url.find("://");
    size_t start = at == std::string::npos ? 0 : at + 3;
    size_t end = url.find_first_of("/?#", start);
    std::string auth = url.substr(start, end == std::string::npos ? std::string::npos : end - start);
    size_t user = auth.rfind('@');
    if (user != std::string::npos)
        auth = auth.substr(user + 1);
    std::string host;
    if (!auth.empty() && auth[0] == '[')
        host = auth.substr(1, auth.find(']') == std::string::npos ? std::string::npos : auth.find(']') - 1);
    else
        host = auth.substr(0, auth.find(':'));
    for (auto &c : host)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    while (!host.empty() && host.back() == '.')
        host.pop_back();
    return host;
}

inline bool TlsHostMatches(const std::string &host, const std::string &pattern)
{
    if (pattern.empty() || host.empty())
        return false;
    if (pattern[0] != '.')
        return host == pattern;
    return host == pattern.substr(1) || (host.size() > pattern.size() && host.compare(host.size() - pattern.size(), pattern.size(), pattern) == 0);
}

// True when a request to url must verify the certificate and the host name.
inline bool TlsVerifies(const std::string &url, const TlsPolicy &p)
{
    std::string host = UrlHost(url);
    for (auto &h : p.protectedHosts)
        if (TlsHostMatches(host, h))
            return true;
    for (auto &h : p.insecureHosts)
        if (TlsHostMatches(host, h))
            return false;
    return true;
}
