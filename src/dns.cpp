// Thread-safe gethostbyname/gethostbyname2 for libcurl.
//
// The toolchain's libcurl has no threaded resolver and calls musl's gethostbyname(), which returns
// a static buffer. With the cover threads, the catalog and the download connections resolving at
// the same time, one thread's Curl_he2ai read a hostent another thread was overwriting (SIGBUS in
// a "cover" thread). The Makefile links with --wrap for both names, so every caller lands here and
// gets the reentrant gethostbyname2_r with a per-thread buffer.
#include <netdb.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <mutex>
#include <time.h>
#include <string.h>
#include <string>
#include <unistd.h>
#include <map>
#include <vector>

namespace
{
struct HostBuffer
{
    struct hostent host;
    char data[4096];
};

pthread_key_t s_key;
bool s_keyReady = false;
std::mutex s_keyMutex;

HostBuffer *ThreadBuffer()
{
    {
        std::lock_guard<std::mutex> lock(s_keyMutex);
        if (!s_keyReady)
        {
            pthread_key_create(&s_key, free);
            s_keyReady = true;
        }
    }
    HostBuffer *buffer = static_cast<HostBuffer *>(pthread_getspecific(s_key));
    if (!buffer)
    {
        buffer = static_cast<HostBuffer *>(calloc(1, sizeof(HostBuffer)));
        if (buffer)
            pthread_setspecific(s_key, buffer);
    }
    return buffer;
}
// The last addresses each name resolved to: a lookup that fails (a transient "Couldn't resolve host" stopped a trailer for good in
// 1a4ddba5's log) is tried once more and then answered from here. Kept for the session; names are few (portal, CDN, covers).
struct Known
{
    int length = 0;
    std::vector<std::string> addrs;
    time_t at = 0; // when it was resolved
};
// A name resolved less than this long ago is answered from here without asking the resolver again: the trailer's 4 range connections
// each looked the CDN host up per request and got "Couldn't resolve host" in ~20 ms many times a minute (6f36201d's log).
const time_t kPinSeconds = 600;
std::mutex s_knownMutex;
std::map<std::string, Known> s_known;

void Remember(const char *name, int family, const struct hostent *h)
{
    if (!h || !h->h_addr_list || h->h_length <= 0 || h->h_length > 16)
        return;
    Known k;
    k.length = h->h_length;
    for (int i = 0; h->h_addr_list[i] && i < 8; i++)
        k.addrs.push_back(std::string(h->h_addr_list[i], (size_t)h->h_length));
    if (k.addrs.empty())
        return;
    k.at = time(nullptr);
    std::lock_guard<std::mutex> lock(s_knownMutex);
    s_known[std::string(name) + (family == AF_INET6 ? "#6" : "#4")] = k;
}

// A hostent for the remembered addresses, built in the thread's buffer.
struct hostent *FromKnown(HostBuffer *buffer, const char *name, int family, bool freshOnly)
{
    Known k;
    {
        std::lock_guard<std::mutex> lock(s_knownMutex);
        auto it = s_known.find(std::string(name) + (family == AF_INET6 ? "#6" : "#4"));
        if (it == s_known.end())
            return nullptr;
        k = it->second;
    }
    if (freshOnly && time(nullptr) - k.at > kPinSeconds)
        return nullptr;
    size_t nameLen = strlen(name) + 1, n = k.addrs.size();
    size_t need = nameLen + sizeof(char *) * (1 + n + 1) + n * (size_t)k.length + 16;
    if (need > sizeof(buffer->data))
        return nullptr;
    char *p = buffer->data;
    char **aliases = (char **)(((uintptr_t)p + 7) & ~(uintptr_t)7);
    aliases[0] = nullptr;
    char **list = aliases + 1;
    char *addr = (char *)(list + n + 1);
    for (size_t i = 0; i < n; i++)
    {
        memcpy(addr, k.addrs[i].data(), (size_t)k.length);
        list[i] = addr;
        addr += k.length;
    }
    list[n] = nullptr;
    memcpy(addr, name, nameLen);
    buffer->host.h_name = addr;
    buffer->host.h_aliases = aliases;
    buffer->host.h_addrtype = family;
    buffer->host.h_length = k.length;
    buffer->host.h_addr_list = list;
    return &buffer->host;
}
} // namespace

extern "C" {
struct hostent *__wrap_gethostbyname2(const char *name, int family)
{
    HostBuffer *buffer = ThreadBuffer();
    if (!buffer)
    {
        h_errno = NO_RECOVERY;
        return nullptr;
    }
    struct hostent *result = FromKnown(buffer, name, family, true);
    if (result)
        return result;
    int error = 0;
    for (int attempt = 0; attempt < 2 && !result; attempt++)
    {
        if (attempt)
            usleep(200 * 1000);
        if (gethostbyname2_r(name, family, &buffer->host, buffer->data, sizeof(buffer->data), &result, &error) != 0)
            result = nullptr;
    }
    if (result)
        Remember(name, family, result);
    else
    {
        result = FromKnown(buffer, name, family, false);
        if (!result)
            h_errno = error ? error : HOST_NOT_FOUND;
    }
    return result;
}

struct hostent *__wrap_gethostbyname(const char *name)
{
    return __wrap_gethostbyname2(name, AF_INET);
}
}
