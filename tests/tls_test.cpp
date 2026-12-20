// Host test of src/tls_policy.hpp: which HTTPS requests verify the certificate.
#include "../src/tls_policy.hpp"
#include <stdio.h>

static int s_fail = 0;
#define CHECK(x) \
    do \
    { \
        if (!(x)) \
        { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); \
            s_fail = 1; \
        } \
    } while (0)

int main()
{
    CHECK(UrlHost("https://cat.example.com:8443/games.json?x=1") == "cat.example.com");
    CHECK(UrlHost("Cat.Example.COM:8443/x") == "cat.example.com");
    CHECK(UrlHost(std::string("user:pw") + "@cat.example.com/a") == "cat.example.com"); // user info (split: no e-mail look-alike)
    CHECK(UrlHost("http://[::1]:80/x") == "::1");
    CHECK(UrlHost("portal.example.org") == "portal.example.org");
    CHECK(UrlHost("example.com./x") == "example.com");
    CHECK(UrlHost("https://example.com#frag") == "example.com");

    TlsPolicy none;
    CHECK(TlsVerifies("https://cat.example.com/", none)); // default: verified

    TlsPolicy p;
    p.protectedHosts = {"github.com", ".github.com", ".githubusercontent.com", "portal.example.org", "updates.example.org"};
    p.insecureHosts = {"example.com", "portal.example.org", "github.com", "raw.githubusercontent.com", "updates.example.org"};
    CHECK(!TlsVerifies("https://example.com/games.json", p));
    CHECK(!TlsVerifies("https://example.com:443/pkg/x.pkg", p));
    CHECK(TlsVerifies("https://example.org/x.pkg", p));               // not opted out
    CHECK(TlsVerifies("https://cat.example.com/x", p));               // an opted-out host doesn't cover its subdomains
    CHECK(TlsVerifies("https://portal.example.org/api", p));          // protected wins
    CHECK(TlsVerifies("https://github.com/o/r/releases", p));
    CHECK(TlsVerifies("https://gist.github.com/x", p));
    CHECK(TlsVerifies("https://raw.githubusercontent.com/x", p));
    CHECK(TlsVerifies("https://updates.example.org/manifest.json", p));
    CHECK(!TlsHostMatches("notgithub.com", ".github.com") && TlsHostMatches("github.com", ".github.com"));
    CHECK(!TlsHostMatches("evilexample.com", "example.com") && TlsHostMatches("a.b.github.com", ".github.com"));
    if (s_fail)
        return 1;
    printf("tls_test: ok\n");
    return 0;
}
