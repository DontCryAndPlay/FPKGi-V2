/* tools/tls_check.sh: one HTTPS request with the console's curl 7.64.1 / PolarSSL 1.3.9 and the app's options (http.cpp, tls.cpp):
   certificate and host name verified against the CA bundle. usage: tls_probe <cacert.pem> <label> <url>
   Prints "label | PASS/FAIL (curl code, HTTP status) | cipher | redirect hosts | error"; exit 0 on PASS. */
#include <curl/curl.h>
#include <stdio.h>
#include <string.h>
static char cipher[128], hops[1024];
static int dbg(CURL *h, curl_infotype t, char *d, size_t n, void *u)
{
    (void)h; (void)u;
    if (t != CURLINFO_TEXT) return 0;
    char line[512]; size_t m = n < sizeof(line) - 1 ? n : sizeof(line) - 1; memcpy(line, d, m); line[m] = 0;
    char *p = strstr(line, "cipher is ");
    if (p) { snprintf(cipher, sizeof(cipher), "%s", p + 10); cipher[strcspn(cipher, "\r\n")] = 0; }
    if (!strncmp(line, "Issue another request to this URL: '", 36)) {
        char *h0 = line + 36; char *e = strstr(h0, "://"); if (e) h0 = e + 3; size_t k = strcspn(h0, "/:'");
        size_t L = strlen(hops); if (L < sizeof(hops) - 80) { snprintf(hops + L, sizeof(hops) - L, " -> %.*s", (int)k, h0); }
    }
    return 0;
}
static size_t sink(char *p, size_t s, size_t n, void *u) { (void)p; size_t *t = u; *t += s * n; return *t > 65536 ? 0 : s * n; }
int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    curl_global_init(CURL_GLOBAL_ALL);
    CURL *h = curl_easy_init();
    char err[CURL_ERROR_SIZE] = "";
    size_t got = 0;
    curl_easy_setopt(h, CURLOPT_URL, argv[3]);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_USERAGENT, "UnityOrbisBridge | FW: 9.00");
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(h, CURLOPT_CAINFO, argv[1]);
    curl_easy_setopt(h, CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2);
    curl_easy_setopt(h, CURLOPT_USE_SSL, CURLUSESSL_TRY);
    curl_easy_setopt(h, CURLOPT_FAILONERROR, 0L);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(h, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(h, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(h, CURLOPT_RANGE, "0-0");
    curl_easy_setopt(h, CURLOPT_ERRORBUFFER, err);
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, sink);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &got);
    curl_easy_setopt(h, CURLOPT_VERBOSE, 1L);
    curl_easy_setopt(h, CURLOPT_DEBUGFUNCTION, dbg);
    CURLcode rc = curl_easy_perform(h);
    long code = 0; curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
    int ok = rc == CURLE_OK || rc == CURLE_WRITE_ERROR;
    printf("%s | %s (curl %d, HTTP %ld) | %s |%s | %s\n", argv[2], ok ? "PASS" : "FAIL", rc, code, cipher[0] ? cipher : "-", hops[0] ? hops : " -", ok ? "" : err);
    return ok ? 0 : 1;
}
