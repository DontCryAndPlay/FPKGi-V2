#include "covers.hpp"
#include "gfx.hpp"
#include "http.hpp"
#include "render.hpp"
#include "log.hpp"
#include "util.hpp"

#include "threads.hpp"
#include <stdlib.h>

#include <atomic>
#include <iterator>
#include <condition_variable>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace Covers
{
namespace
{
struct Entry
{
    SDL_Texture *texture = nullptr;
    bool failed = false;
    bool pending = false;
    bool inLru = false;
    std::list<std::string>::iterator lru;
};

struct Request
{
    std::string key;
    std::string url;
    int box;
};

struct Result
{
    std::string key;
    SDL_Surface *surface;
    bool opaque; // no transparent pixel: drawn without blending (much cheaper in software)
};

bool IsOpaque(SDL_Surface *s)
{
    if (!s || s->format->format != SDL_PIXELFORMAT_ARGB8888)
        return false;
    for (int y = 0; y < s->h; y++)
    {
        const uint32_t *row = (const uint32_t *)((const uint8_t *)s->pixels + y * s->pitch);
        for (int x = 0; x < s->w; x++)
            if ((row[x] >> 24) != 0xFF)
                return false;
    }
    return true;
}

const int kWorkers = 4; // parallel fetches (HttpFetch allows 4); decode/scale stays one at a time
const size_t kMaxSmall = 300;  // thumbnails kept
const size_t kMaxLarge = 24;   // big detail covers kept
const size_t kMaxHuge = 3;     // full-screen screenshots (box > 600, ~2-4 MB each) kept
const size_t kMaxQueue = 48;   // pending requests beyond this drop the oldest

SDL_Renderer *s_renderer = nullptr;
std::unordered_map<std::string, Entry> s_entries; // UI thread only
std::list<std::string> s_lruSmall, s_lruLarge, s_lruHuge; // most recent at front

std::mutex s_mutex; // guards the queues below
std::deque<Request> s_queue;
std::vector<Result> s_results;
std::mutex s_decodeMutex; // image decode/scale, one at a time (bounded memory)

// Downloaded image bytes by URL, so the same cover at another size (list -> details) is decoded
// again without the network. LRU, bounded by count and bytes.
const size_t kMaxBytesEntries = 300;
const size_t kMaxBytesTotal = 64 * 1024 * 1024;
struct BytesEntry
{
    std::shared_ptr<std::string> data;
    std::list<std::string>::iterator lru;
};
std::mutex s_bytesMutex;
std::unordered_map<std::string, BytesEntry> s_bytes;
std::list<std::string> s_bytesLru; // most recent at front
size_t s_bytesTotal = 0;

std::shared_ptr<std::string> CachedBytes(const std::string &url)
{
    std::lock_guard<std::mutex> lock(s_bytesMutex);
    auto it = s_bytes.find(url);
    if (it == s_bytes.end())
        return nullptr;
    s_bytesLru.splice(s_bytesLru.begin(), s_bytesLru, it->second.lru);
    return it->second.data;
}

void StoreBytes(const std::string &url, const std::shared_ptr<std::string> &data)
{
    if (data->size() > kMaxBytesTotal / 4)
        return;
    std::lock_guard<std::mutex> lock(s_bytesMutex);
    if (s_bytes.count(url))
        return;
    s_bytesLru.push_front(url);
    s_bytes[url] = BytesEntry{data, s_bytesLru.begin()};
    s_bytesTotal += data->size();
    while (!s_bytesLru.empty() && (s_bytes.size() > kMaxBytesEntries || s_bytesTotal > kMaxBytesTotal))
    {
        auto old = s_bytes.find(s_bytesLru.back());
        s_bytesTotal -= old->second.data->size();
        s_bytes.erase(old);
        s_bytesLru.pop_back();
    }
}

// UI thread: boxes that have a texture, per URL (to show another size while one is scaled).
std::unordered_map<std::string, std::vector<int>> s_readyBoxes;

void NoteReady(const std::string &key, bool ready)
{
    size_t bar = key.find('|');
    if (bar == std::string::npos)
        return;
    int box = atoi(key.c_str());
    std::vector<int> &boxes = s_readyBoxes[key.substr(bar + 1)];
    for (size_t i = 0; i < boxes.size(); i++)
        if (boxes[i] == box)
        {
            if (!ready)
                boxes.erase(boxes.begin() + i);
            return;
        }
    if (ready)
        boxes.push_back(box);
}

std::string Key(const std::string &url, int box)
{
    return std::to_string(box) + "|" + url;
}

std::atomic<bool> s_paused(false);

void Worker()
{
    while (true)
    {
        if (s_paused)
        {
            SleepMs(50);
            continue;
        }
        Request req;
        bool have = false;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (!s_queue.empty())
            {
                // Newest request first: that's what is on screen now.
                req = s_queue.back();
                s_queue.pop_back();
                have = true;
            }
        }
        if (!have)
        {
            SleepMs(30);
            continue;
        }

        SDL_Surface *scaled = nullptr;
        std::string url = ProperFormatUrl(req.url);
        std::shared_ptr<std::string> body = CachedBytes(url);
        if (!body && IsValidUrl(url))
        {
            std::shared_ptr<std::string> fetched = std::make_shared<std::string>();
            if (HttpFetch(url, *fetched, nullptr, 30, 16 * 1024 * 1024))
            {
                body = fetched;
                StoreBytes(url, body);
            }
        }
        if (body)
        {
            std::lock_guard<std::mutex> lock(s_decodeMutex);
            std::string why;
            SDL_Surface *img = DecodeImage(body->data(), body->size(), &why);
            if (img)
            {
                scaled = ScaleSurfaceFit(img, req.box, req.box);
                SDL_FreeSurface(img);
            }
            else
                LogFmt(LOG_DEBUG, "Cover decode failed (%s): %s", why.c_str(), url.c_str());
        }

        bool opaque = IsOpaque(scaled);
        if (scaled && RenderGpuActive() && scaled->format->format != SDL_PIXELFORMAT_ABGR8888)
        {
            // The GPU renderer's texture format, here rather than in Pump on the UI thread.
            SDL_Surface *rgba = SDL_ConvertSurfaceFormat(scaled, SDL_PIXELFORMAT_ABGR8888, 0);
            if (rgba)
            {
                SDL_FreeSurface(scaled);
                scaled = rgba;
            }
        }
        std::lock_guard<std::mutex> lock(s_mutex);
        s_results.push_back(Result{req.key, scaled, opaque});
    }
}

void Touch(Entry &e, const std::string &key, int box)
{
    std::list<std::string> &lru = box > 600 ? s_lruHuge : box > 200 ? s_lruLarge : s_lruSmall;
    if (e.inLru)
        lru.erase(e.lru);
    lru.push_front(key);
    e.lru = lru.begin();
    e.inLru = true;
}

void Evict(std::list<std::string> &lru, size_t max)
{
    while (lru.size() > max)
    {
        std::string key = lru.back();
        lru.pop_back();
        auto it = s_entries.find(key);
        if (it == s_entries.end())
            continue;
        if (it->second.pending)
            it->second.inLru = false; // its list node is gone
        else
        {
            if (it->second.texture)
            {
                RDestroyTexture(it->second.texture);
                NoteReady(key, false);
            }
            s_entries.erase(it);
        }
    }
}
} // namespace

void Start(SDL_Renderer *renderer)
{
    s_renderer = renderer;
    static bool started = false;
    if (started)
        return;
    started = true;
    for (int i = 0; i < kWorkers; i++)
        StartThread("cover", Worker);
}

SDL_Texture *Get(const std::string &url, int box)
{
    if (url.empty())
        return nullptr;
    std::string key = Key(url, box);
    auto it = s_entries.find(key);
    if (it != s_entries.end())
    {
        if (it->second.texture)
            Touch(it->second, key, box);
        return it->second.texture;
    }

    Entry &e = s_entries[key];
    e.pending = true;
    std::lock_guard<std::mutex> lock(s_mutex);
    s_queue.push_back(Request{key, url, box});
    while (s_queue.size() > kMaxQueue)
    {
        // Forget the oldest request so it is asked again if it comes back on screen.
        s_entries.erase(s_queue.front().key);
        s_queue.pop_front();
    }
    return nullptr;
}

SDL_Texture *GetOrOther(const std::string &url, int box, bool *exact, bool request)
{
    *exact = true;
    SDL_Texture *tex = nullptr;
    if (request)
        tex = Get(url, box);
    else
    {
        auto it = s_entries.find(Key(url, box));
        if (it != s_entries.end())
            tex = it->second.texture;
    }
    if (tex || url.empty())
        return tex;
    auto it = s_readyBoxes.find(url);
    if (it == s_readyBoxes.end() || it->second.empty())
        return nullptr;
    // The largest size already on hand (a thumbnail while the big one is being scaled).
    int best = 0;
    for (int b : it->second)
        best = b > best ? b : best;
    auto e = s_entries.find(Key(url, best));
    if (e == s_entries.end() || !e->second.texture)
        return nullptr;
    *exact = false;
    return e->second.texture;
}

bool Failed(const std::string &url, int box)
{
    if (url.empty())
        return true;
    auto it = s_entries.find(Key(url, box));
    return it != s_entries.end() && it->second.failed;
}

bool Pump()
{
    std::vector<Result> results;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        results.swap(s_results);
    }
    if (results.empty())
        return false;

    // At most ~4 ms of uploads a frame (at least one): a burst of finished covers at start-up made single frames take hundreds of ms.
    // What is left goes back to the front of the results for the next frame.
    int64_t t0 = NowMs();
    size_t done = 0;
    for (auto &res : results)
    {
        if (done > 0 && NowMs() - t0 >= 4)
            break;
        done++;
        auto it = s_entries.find(res.key);
        if (it == s_entries.end())
        {
            // Dropped from the queue meanwhile (or evicted): keep it anyway, it was paid for.
            it = s_entries.emplace(res.key, Entry()).first;
        }
        Entry &e = it->second;
        e.pending = false;
        if (e.texture)
        {
            // Asked twice (dropped from the queue and asked again): keep the first one.
            if (res.surface)
                SDL_FreeSurface(res.surface);
            continue;
        }
        if (res.surface)
        {
            e.texture = RCreateTextureFromSurface(s_renderer, res.surface);
            SDL_FreeSurface(res.surface);
            if (e.texture)
                RSetTextureBlendMode(e.texture, res.opaque ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
        }
        e.failed = e.texture == nullptr;
        if (e.texture)
            NoteReady(res.key, true);
        int box = atoi(res.key.c_str());
        if (e.texture)
            Touch(e, res.key, box);
    }
    if (done < results.size())
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_results.insert(s_results.begin(), std::make_move_iterator(results.begin() + done), std::make_move_iterator(results.end()));
    }
    Evict(s_lruSmall, kMaxSmall);
    Evict(s_lruLarge, kMaxLarge);
    Evict(s_lruHuge, kMaxHuge);
    return true;
}

void ReleaseTextures()
{
    Evict(s_lruSmall, 0);
    Evict(s_lruLarge, 0);
    Evict(s_lruHuge, 0);
}

void TrimQueue()
{
    std::lock_guard<std::mutex> lock(s_mutex);
    while (s_queue.size() > 16)
    {
        s_entries.erase(s_queue.front().key);
        s_queue.pop_front();
    }
}
void SetPaused(bool paused)
{
    s_paused = paused;
}
} // namespace Covers
