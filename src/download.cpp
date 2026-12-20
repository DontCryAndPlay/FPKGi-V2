// Adapted from UnityOrbisBridge (FPKGi 1.10) plugin/source/download.cpp: same engine
// (ranged pieces, ordered writer, ".resume" prefix, range probe, single-stream fallback,
// adaptive per-host profiles), without the Unity/dialog glue.
#include "download.hpp"
#include "log.hpp"
#include "system.hpp"
#include "tls.hpp"
#include "util.hpp"

#include <atomic>
#include "threads.hpp"
#ifndef HOST_DLTEST
#include <polarssl/ssl.h>
#endif
#include "net_trace.hpp"
#include <inttypes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <curl/curl.h>
#include <orbis/libkernel.h>

#include <fcntl.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// Segmented (multi-connection) downloader.
//
// A single TCP stream over a long-RTT link is capped by its receive window and by
// one core doing TLS; fetching byte ranges over several keep-alive connections at
// once is what fills a 1 Gbps link from far away.
//
// The console's hard drive, however, collapses when several streams write to
// different places of a file at once, so connections download small pieces into
// memory and a single writer appends them to disk strictly in order. The
// ".resume" file is therefore always a plain prefix of the download, which is
// also how resuming works (and what the old single-stream downloader left).

static const int kExtraPieces = 4; // pieces buffered beyond one per connection, so one slow piece doesn't stall the rest
static const size_t kWriteBufferSize = 1024 * 1024; // single-stream fallback
static const int kMaxRetries = 6;
static const int kMaxConnections = 24;
static const char *kConnectionsFile = "/user/data/FPKGi/download_connections.txt";
static const char *kOptionsFile = "/user/data/FPKGi/download_options.txt";
static const char *kProfilesFile = "/user/data/FPKGi/download_profiles.txt";

// Knob steps the adaptive controller can move through, low to high.
static const int kConnSteps[] = { 4, 8, 12, 16, 20, 24 };
// FreeBSD's auto-tuning (no SO_RCVBUF) stayed at ~66 KB on the console (27 MB/s); 512 KB is the
// effective maximum there (1 MB requested gives 512 KB), so the tuner always uses 512 KB and never
// tries the larger steps (they stay for rcvbuf_kb= in download_options.txt).
static const int kRcvStepsKb[] = { 512, 1024, 2048, 4096 };
static const int kConnStepCount = sizeof(kConnSteps) / sizeof(kConnSteps[0]);
static const int kRcvStepCount = sizeof(kRcvStepsKb) / sizeof(kRcvStepsKb[0]);
static const int kDefaultConnIdx = 3; // 16 connections for a host seen for the first time
static const int kDefaultRcvIdx = 0;  // 512 KB
static const int64_t kAdaptiveMinSize = 64LL * 1024 * 1024;

// Tunables, overridable with "key=value" lines in kOptionsFile. The network
// defaults match the plain requests that are known to work on the console;
// raising socket or curl buffers is opt-in.
struct DownloadOptions
{
    int connections = 8;
    int64_t pieceSize = 4LL * 1024 * 1024; // piece_mb
    int socketBuffer = 512 * 1024;         // rcvbuf_kb (0 = leave it to the system: auto-tuning, slow here)
    long curlBuffer = 512 * 1024;          // curl_buffer_kb (curl's maximum), 0 = curl default (16 KB)
    bool keepAlive = false;                // keepalive
    long lowSpeedTime = 20;                // low_speed_time, seconds under 32 KB/s before retrying
    bool manualConnections = false;        // set in download_connections.txt / options / API
    bool manualRcvbuf = false;             // set in options
    // Diagnostics (download_options.txt):
    bool httpTest = false;                 // http_test=1: https:// -> http:// (measures the TLS cost)
    bool uiIdle = false;                   // ui_idle=1: the UI draws ~1 frame/s while downloading
    int downloadPrio = 0;                  // dl_prio=N: priority of the connection threads (0 = default)
    int uiPrio = 0;                        // ui_prio=N: priority of the UI thread during downloads
    bool readAhead = true;                 // read_ahead=0: PolarSSL reads the socket record by record again
    int writerPrio = 600;                  // writer_prio=N: the writer (task worker) during a download
    int64_t writeMax = 16LL * 1024 * 1024; // write_mb: most bytes per pwritev (consecutive pieces coalesced)
};

static DownloadOptions s_options;
static std::atomic<int> s_socketBufferBytes(0);

struct HostProfile
{
    std::string host;
    int connIdx = kDefaultConnIdx;
    int rcvIdx = kDefaultRcvIdx;
    int capConnIdx = kConnStepCount - 1;
    int capRcvIdx = kRcvStepCount - 1;
    int64_t bestKbps = 0;  // best average speed seen with a settled config
    int trial = 0;         // 0 none, 1 connections raised for this download (2, rcvbuf raised, only in old files)
};

std::atomic<bool> downloadActive(false);
std::atomic<int64_t> downloadStartMs(0);
std::atomic<bool> cancelDownload(false);
std::atomic<int> downloadProgress(0);
std::atomic<int64_t> totalFileSize(0);
std::atomic<int64_t> currentSize(0);
std::atomic<int64_t> downloadSpeedBps(0);
std::atomic<bool> hasDownloadCompleted(false);
std::atomic<bool> downloadErrorOccured(false);
std::atomic<bool> downloadUsedRanges(false);
std::atomic<int> downloadConnectionsInUse(0);
std::atomic<long> downloadLastHttpError(0);

static void ResetDownloadState()
{
    // cancelDownload is reset by the task worker when a task starts, so an early cancel isn't lost.
    downloadProgress = 0;
    totalFileSize = 0;
    currentSize = 0;
    downloadSpeedBps = 0;
    downloadUsedRanges = false;
    downloadConnectionsInUse = 0;
    downloadLastHttpError = 0;
    hasDownloadCompleted = false;
    downloadErrorOccured = false;
}

// The toolchain header declares it taking size_t; libkernel writes the size through a pointer.
static size_t FlexibleMemoryFreeMb()
{
    size_t bytes = 0;
    int (*query)(size_t *) = (int (*)(size_t *))(void *)sceKernelAvailableFlexibleMemorySize;
    return query(&bytes) == 0 ? bytes / (1024 * 1024) : 0;
}

static std::atomic<int> s_connections(0);
static std::mutex s_curlInitMutex;
static bool s_curlInitDone = false;

// Lazy and guarded (no std::call_once): runs on the first network request, never at start-up,
// so a problem here can't keep the UI from appearing, and it is logged around the call.
void EnsureCurlGlobalInit()
{
    std::lock_guard<std::mutex> lock(s_curlInitMutex);
    if (s_curlInitDone)
        return;
    s_curlInitDone = true;
    LogFmt(LOG_INFO, "curl_global_init: start (%s)", curl_version());
    CURLcode rc = curl_global_init(CURL_GLOBAL_ALL);
    LogFmt(rc == CURLE_OK ? LOG_INFO : LOG_ERROR, "curl_global_init: %d (%s)", (int)rc, curl_easy_strerror(rc));
}

void SetDownloadConnections(int count)
{
    if (count < 1)
        count = 1;
    if (count > kMaxConnections)
        count = kMaxConnections;
    s_connections.store(count);
}

static int Clamp(long value, long low, long high)
{
    return (int)(value < low ? low : value > high ? high : value);
}

static void LoadDownloadOptions()
{
    DownloadOptions options;

    // Builds whose managed side can't call SetDownloadConnections() use these files instead.
    FILE *f = fopen(kConnectionsFile, "r");
    if (f)
    {
        int value = 0;
        if (fscanf(f, "%d", &value) == 1)
        {
            options.connections = Clamp(value, 1, kMaxConnections);
            options.manualConnections = true;
        }
        fclose(f);
    }

    f = fopen(kOptionsFile, "r");
    if (f)
    {
        // One "key=value" per line; non-numeric values (heap=system) are read elsewhere.
        char line[160], key[64], text[64];
        while (fgets(line, sizeof(line), f))
        {
            if (sscanf(line, " %63[^= \t\r\n] = %63s", key, text) != 2)
                continue;
            char *end = nullptr;
            long value = strtol(text, &end, 10);
            if (end == text)
                continue;
            if (strcmp(key, "connections") == 0)
            {
                options.connections = Clamp(value, 1, kMaxConnections);
                options.manualConnections = true;
            }
            else if (strcmp(key, "piece_mb") == 0)
                options.pieceSize = (int64_t)Clamp(value, 1, 32) * 1024 * 1024;
            else if (strcmp(key, "rcvbuf_kb") == 0)
            {
                options.socketBuffer = Clamp(value, 0, 8192) * 1024;
                options.manualRcvbuf = true;
            }
            else if (strcmp(key, "curl_buffer_kb") == 0)
                options.curlBuffer = Clamp(value, 0, 512) * 1024L;
            else if (strcmp(key, "keepalive") == 0)
                options.keepAlive = value != 0;
            else if (strcmp(key, "low_speed_time") == 0)
                options.lowSpeedTime = Clamp(value, 5, 300);
            else if (strcmp(key, "http_test") == 0)
                options.httpTest = value != 0;
            else if (strcmp(key, "ui_idle") == 0)
                options.uiIdle = value != 0;
            else if (strcmp(key, "dl_prio") == 0)
                options.downloadPrio = value ? Clamp(value, 256, 767) : 0;
            else if (strcmp(key, "ui_prio") == 0)
                options.uiPrio = value ? Clamp(value, 256, 767) : 0;
            else if (strcmp(key, "writer_prio") == 0)
                options.writerPrio = value ? Clamp(value, 256, 767) : 0;
            else if (strcmp(key, "read_ahead") == 0)
                options.readAhead = value != 0;
            else if (strcmp(key, "write_mb") == 0)
                options.writeMax = (int64_t)Clamp(value, 1, 64) * 1024 * 1024;
        }
        fclose(f);
    }

    int forced = s_connections.load();
    if (forced > 0)
    {
        options.connections = forced;
        options.manualConnections = true;
    }

    s_options = options;
    s_socketBufferBytes.store(options.socketBuffer);
    printAndLogFmt(0, "Download options: connections=%s%d piece_mb=%d rcvbuf_kb=%s%d curl_buffer_kb=%ld keepalive=%d low_speed_time=%ld",
                   options.manualConnections ? "" : "auto:", options.connections, (int)(options.pieceSize >> 20),
                   options.manualRcvbuf ? "" : "auto:", options.socketBuffer / 1024,
                   options.curlBuffer / 1024, options.keepAlive, options.lowSpeedTime);
}

bool DownloadUiIdle()
{
    return s_options.uiIdle && downloadActive.load();
}

std::string DownloadOptionString(const char *wanted)
{
    FILE *f = fopen(kOptionsFile, "r");
    if (!f)
        return "";
    char line[160], key[64], text[64];
    std::string value;
    while (fgets(line, sizeof(line), f))
        if (sscanf(line, " %63[^= \t\r\n] = %63s", key, text) == 2 && strcmp(key, wanted) == 0)
            value = text;
    fclose(f);
    return value;
}

bool DownloadOptionsWantSystemHeap()
{
    FILE *f = fopen(kOptionsFile, "r");
    if (!f)
        return false;
    char line[160], key[64], text[64];
    bool want = false;
    while (fgets(line, sizeof(line), f))
        if (sscanf(line, " %63[^= \t\r\n] = %63s", key, text) == 2 && strcmp(key, "heap") == 0)
            want = strcmp(text, "system") == 0;
    fclose(f);
    return want;
}

int GetDownloadConnections()
{
    return s_options.connections;
}

static std::atomic<bool> s_rcvbufLogged(false); // once per download

static int EffectiveRcvbuf(int fd)
{
    int value = -1;
    socklen_t len = sizeof(value);
    if (getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &value, &len) != 0)
        return -1;
    return value;
}

static int SocketOptionsCallback(void *, curl_socket_t fd, curlsocktype)
{
    int one = 1;
    setsockopt(fd, SOL_SOCKET, 0x0800, &one, sizeof(one)); // FreeBSD SO_NOSIGPIPE (see http.cpp)
    int size = s_socketBufferBytes.load();
    int before = EffectiveRcvbuf(fd);
    int rc = 0;
    // 0 = don't touch it: FreeBSD only auto-tunes the receive window when SO_RCVBUF isn't set.
    if (size > 0)
        rc = setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
    if (!s_rcvbufLogged.exchange(true))
        printAndLogFmt(1, "Socket receive buffer: default %d, requested %d (rc %d), now %d bytes (before connect)", before, size, rc,
                       EffectiveRcvbuf(fd));
    return CURL_SOCKOPT_OK;
}

static void ApplyCommonOptions(CURL *handle, const std::string &userAgent)
{
    curl_easy_setopt(handle, CURLOPT_USERAGENT, userAgent.c_str());
    curl_easy_setopt(handle, CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2);
    curl_easy_setopt(handle, CURLOPT_USE_SSL, CURLUSESSL_TRY);
    curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(handle, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(handle, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 15L);
    // Pieces are written in order, so a stalled connection holds everyone back: retry it early.
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_LIMIT, 32L * 1024);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_TIME, s_options.lowSpeedTime);
    curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
    if (s_options.keepAlive)
        curl_easy_setopt(handle, CURLOPT_TCP_KEEPALIVE, 1L);
    if (s_options.curlBuffer > 0)
        curl_easy_setopt(handle, CURLOPT_BUFFERSIZE, s_options.curlBuffer);
    curl_easy_setopt(handle, CURLOPT_SOCKOPTFUNCTION, SocketOptionsCallback);
}


static int IndexForValue(const int *steps, int count, int value)
{
    int best = 0;
    int bestDiff = steps[0] > value ? steps[0] - value : value - steps[0];
    for (int i = 1; i < count; i++)
    {
        int diff = steps[i] > value ? steps[i] - value : value - steps[i];
        if (diff < bestDiff)
        {
            bestDiff = diff;
            best = i;
        }
    }
    return best;
}

static std::string HostFromUrl(const std::string &url)
{
    size_t scheme = url.find("://");
    size_t start = scheme == std::string::npos ? 0 : scheme + 3;
    size_t slash = url.find('/', start);
    std::string host = url.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
    size_t at = host.find('@');
    if (at != std::string::npos)
        host = host.substr(at + 1);
    return host;
}

static void ReadProfiles(std::vector<HostProfile> &profiles)
{
    FILE *f = fopen(kProfilesFile, "r");
    if (!f)
        return;

    char line[512];
    bool header = true;
    int version = 1; // 2: 16 connections is the start step, so a cap there is a real cap
    while (fgets(line, sizeof(line), f))
    {
        if (header)
        {
            header = false;
            if (strncmp(line, "FPKGI-PROFILES", 14) == 0)
            {
                sscanf(line + 14, "%d", &version);
                continue;
            }
        }

        HostProfile p;
        char host[256];
        int conn = 8, rcv = 0, capConn = 16, capRcv = 512, trial = 0;
        long long best = 0;
        int fields = sscanf(line, "%255s %d %d %d %d %lld %d", host, &conn, &rcv, &capConn, &capRcv, &best, &trial);
        if (fields >= 5)
        {
            p.host = host;
            p.bestKbps = fields >= 6 ? best : 0;
            p.trial = fields >= 7 ? trial : 0;
            p.connIdx = IndexForValue(kConnSteps, kConnStepCount, conn);
            p.rcvIdx = IndexForValue(kRcvStepsKb, kRcvStepCount, rcv);
            p.capConnIdx = IndexForValue(kConnSteps, kConnStepCount, capConn);
            p.capRcvIdx = IndexForValue(kRcvStepsKb, kRcvStepCount, capRcv);
            // Profiles saved when 16 connections / 512 KB were the top steps weren't capped there:
            // let the tuner explore the new steps (up to 24 connections, 4 MB).
            if (version < 2 && capConn >= 16)
                p.capConnIdx = kConnStepCount - 1;
            if (capRcv >= 512)
                p.capRcvIdx = kRcvStepCount - 1;
            // The tuner no longer raises rcvbuf (FreeBSD caps it at 512 KB): old profiles that did,
            // or never set it, go back to 512 KB, and a pending rcvbuf trial is dropped.
            p.rcvIdx = 0;
            if (p.trial != 1)
                p.trial = 0;
            if (p.capConnIdx < p.connIdx) p.capConnIdx = p.connIdx;
            if (p.capRcvIdx < p.rcvIdx) p.capRcvIdx = p.rcvIdx;
            profiles.push_back(p);
        }
    }
    fclose(f);
}

static HostProfile LoadHostProfile(const std::string &host)
{
    std::vector<HostProfile> profiles;
    ReadProfiles(profiles);
    for (auto &p : profiles)
        if (p.host == host)
            return p;
    HostProfile fresh;
    fresh.host = host;
    return fresh;
}

static void SaveHostProfile(const HostProfile &profile)
{
    std::vector<HostProfile> profiles;
    ReadProfiles(profiles);

    bool found = false;
    for (auto &p : profiles)
        if (p.host == profile.host)
        {
            p = profile;
            found = true;
        }
    if (!found)
        profiles.push_back(profile);

    std::string temp = std::string(kProfilesFile) + ".tmp";
    FILE *f = fopen(temp.c_str(), "w");
    if (!f)
        return;

    fprintf(f, "FPKGI-PROFILES 2\n");
    for (auto &p : profiles)
        fprintf(f, "%s %d %d %d %d %lld %d\n", p.host.c_str(), kConnSteps[p.connIdx], kRcvStepsKb[p.rcvIdx],
                kConnSteps[p.capConnIdx], kRcvStepsKb[p.capRcvIdx], (long long)p.bestKbps, p.trial);
    fclose(f);
    rename(temp.c_str(), kProfilesFile);
}

// Hill-climbs the connection count for one host across downloads (rcvbuf stays at 512 KB, the
// console's effective maximum), so nobody has to tune download_options.txt by hand:
//  - every download >= 64 MB after the first one is a trial of the next step up;
//  - a trial that beats the best speed is kept and the next download tries the step above;
//  - a trial that stalls or fails, or doesn't beat the best, is stepped back and the knob capped
//    there, so no higher value is tried again on that host (the only way down);
//  - a settled download that stalls or fails leaves the profile alone (network trouble).
static void UpdateHostProfile(HostProfile &profile, int64_t totalBytes, int64_t elapsedMs,
                              int stalls, bool failed)
{
    if (elapsedMs <= 0 || totalBytes <= 0)
        return;

    int64_t kbps = totalBytes / elapsedMs; // KB/s

    if (profile.trial != 1 || s_options.manualConnections)
        profile.trial = 0;

    if (profile.trial != 0)
    {
        bool bad = failed || stalls > 0 || kbps < profile.bestKbps * 7 / 10;
        bool improved = !bad && kbps > profile.bestKbps * 103 / 100;

        if (improved)
            profile.bestKbps = kbps;
        else
        {
            if (profile.connIdx > 0)
                profile.connIdx -= 1;
            profile.capConnIdx = profile.connIdx;
        }
        printAndLogFmt(1, "Adaptive: trial connections -> %s, now connections=%d (best %" PRId64 " KB/s).",
                       improved ? "kept" : "reverted", kConnSteps[profile.connIdx], profile.bestKbps);
        profile.trial = 0;
        if (!improved)
            return;
    }
    else
    {
        if (failed || stalls > 0)
            return; // network trouble, not the knobs: leave the profile alone
        if (kbps > profile.bestKbps)
            profile.bestKbps = kbps;
    }

    // Only move a knob the user hasn't pinned in download_options.txt.
    if (!s_options.manualConnections && profile.connIdx < profile.capConnIdx)
    {
        profile.connIdx++;
        profile.trial = 1;
        printAndLogFmt(1, "Adaptive: next download will try connections=%d.", kConnSteps[profile.connIdx]);
    }
}
#pragma region Probe
struct ProbeResult
{
    bool ok = false;
    bool ranges = false;
    int64_t size = -1;
    std::string effectiveUrl;
};

struct ProbeState
{
    CURL *handle;
    int64_t rangeTotal = -1;
};

static size_t ProbeHeader(char *buffer, size_t size, size_t count, void *userData)
{
    ProbeState *state = static_cast<ProbeState *>(userData);
    std::string line(buffer, size * count);

    // A new status line means a redirect hop: forget what the previous hop said.
    if (line.compare(0, 5, "HTTP/") == 0)
        state->rangeTotal = -1;
    else if (strncasecmp(line.c_str(), "Content-Range:", 14) == 0)
    {
        size_t slash = line.find('/');
        if (slash != std::string::npos && line[slash + 1] != '*')
            state->rangeTotal = strtoll(line.c_str() + slash + 1, nullptr, 10);
    }
    return size * count;
}

static size_t ProbeBody(char *, size_t size, size_t count, void *userData)
{
    ProbeState *state = static_cast<ProbeState *>(userData);
    long code = 0;
    curl_easy_getinfo(state->handle, CURLINFO_RESPONSE_CODE, &code);
    // A 200 here would be the whole file: stop, we only wanted the headers.
    return code == 206 ? size * count : 0;
}

static ProbeResult ProbeUrl(const char *url, const std::string &userAgent)
{
    ProbeResult result;
    CURL *handle = curl_easy_init();
    if (!handle)
        return result;

    ProbeState state;
    state.handle = handle;

    ApplyCommonOptions(handle, userAgent);
    curl_easy_setopt(handle, CURLOPT_URL, url);
    TlsApply(handle, url);
    curl_easy_setopt(handle, CURLOPT_RANGE, "0-0");
    curl_easy_setopt(handle, CURLOPT_HEADERFUNCTION, ProbeHeader);
    curl_easy_setopt(handle, CURLOPT_HEADERDATA, &state);
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, ProbeBody);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, &state);

    CURLcode rc = curl_easy_perform(handle);

    long code = 0;
    curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &code);
    if (code >= 400)
        downloadLastHttpError = code;

    char *effective = nullptr;
    if (curl_easy_getinfo(handle, CURLINFO_EFFECTIVE_URL, &effective) == CURLE_OK && effective)
        result.effectiveUrl = effective;

    if (code == 206 && rc == CURLE_OK && state.rangeTotal > 0)
    {
        result.ok = true;
        result.ranges = true;
        result.size = state.rangeTotal;
    }
    else if (code == 200 && (rc == CURLE_OK || rc == CURLE_WRITE_ERROR))
    {
        curl_off_t length = -1;
        curl_easy_getinfo(handle, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length);
        result.ok = true;
        result.size = length;
    }
    else
        printAndLogFmt(3, "Probe of %s failed: HTTP %ld, %s", url, code, curl_easy_strerror(rc));

    curl_easy_cleanup(handle);
    return result;
}
#pragma endregion

#pragma region Job
// A piece can be split while it downloads: when the writer is stuck behind it, an idle connection
// takes the second half of the slowest remaining range (a share). Each share is filled by one
// connection; the piece is ready when every share is.
static const int kMaxShares = 8;
static const int64_t kMinRescue = 1024 * 1024; // don't split ranges with less than this left

struct Share
{
    int64_t from = 0;                // offset in the piece (fixed)
    std::atomic<int64_t> end{0};     // offset where this share stops (shrinks when split)
    std::atomic<int64_t> filled{0};  // bytes done from `from`, written by the share's connection
    bool Done() const { return filled.load() >= end.load() - from; }
};

struct Piece
{
    int64_t start = 0;
    int64_t length = 0;
    char *data = nullptr;
    bool ready = false;  // guarded by Job::mutex
    int shareCount = 0;  // guarded by Job::mutex
    Share shares[kMaxShares];
};

// Per-connection counters, read by the writer every 5 s (relaxed atomics: diagnostics only).
struct ConnStats
{
    std::atomic<int64_t> bytes{0};
    std::atomic<int64_t> writeCalls{0};
    std::atomic<int64_t> performUs{0};  // inside curl_easy_perform
    std::atomic<int64_t> waitBufUs{0};  // in TakePiece waiting for a free piece buffer
    std::atomic<int64_t> connects{0};   // new connections (each one a TLS handshake on https)
    std::atomic<int64_t> handshakeUs{0}; // connect + TLS handshake time of those
    NetTrace net;                         // select / read / ssl_read time (net_trace.cpp)
};
const int kMaxConnStats = 32;

struct Job
{
    ConnStats conn[kMaxConnStats];
    std::atomic<int> nextConn{0};
    std::atomic<bool> tlsLogged{false};
    std::atomic<int> rescues{0};
    std::string url;
    std::string fallbackUrl;
    std::string userAgent;

    size_t pieceCount = 0;
    std::unique_ptr<Piece[]> pieces;

    // Everything below up to the atomics is guarded by mutex. Waits poll with short
    // sleeps: timed condition-variable waits crash on the console.
    std::mutex mutex;
    size_t nextPiece = 0;   // next piece handed to a connection
    size_t writtenPieces = 0; // pieces already appended to disk
    std::vector<char *> freeBuffers;

    std::atomic<int> runningWorkers{0};
    std::atomic<bool> failed{false};
    std::atomic<int64_t> received{0};
    std::atomic<int> stalls{0};
};

static void FailJob(Job *job, const char *reason)
{
    if (!job->failed.exchange(true))
        printAndLogFmt(3, "Download failed: %s", reason);
}

static bool JobStopped(Job *job)
{
    return cancelDownload.load() || job->failed.load();
}
#pragma endregion

#pragma region Workers
struct WorkerContext
{
    ConnStats *stats;
    Job *job;
    Piece *piece;
    Share *share;
    bool reachedEnd; // the share was shrunk under us (or is complete): stop this transfer
    size_t index;
    int64_t startedMs;
    CURL *handle;
    bool statusChecked;
    bool badResponse;
};

// Once per download (first connection): which TLS version and ciphersuite were negotiated.
static void LogTlsSession(CURL *handle)
{
    struct curl_tlssessioninfo *info = nullptr;
    if (curl_easy_getinfo(handle, CURLINFO_TLS_SSL_PTR, &info) != CURLE_OK || !info || !info->internals)
    {
        printAndLogFmt(1, "TLS: no session (plain HTTP?)");
        return;
    }
    if (info->backend != CURLSSLBACKEND_POLARSSL) // (host test: OpenSSL)
    {
        printAndLogFmt(1, "TLS backend %d", (int)info->backend);
        return;
    }
#ifndef HOST_DLTEST
    ssl_context *ssl = (ssl_context *)info->internals;
    printAndLogFmt(1, "TLS: %s, %s", ssl_get_version(ssl), ssl_get_ciphersuite(ssl));
#endif
}

static size_t WorkerWrite(char *data, size_t size, size_t count, void *userData)
{
    WorkerContext *ctx = static_cast<WorkerContext *>(userData);
    size_t length = size * count;

    if (JobStopped(ctx->job))
        return 0;

    if (!ctx->statusChecked)
    {
        long code = 0;
        curl_easy_getinfo(ctx->handle, CURLINFO_RESPONSE_CODE, &code);
        if (code != 206)
        {
            ctx->badResponse = true;
            return 0;
        }
        ctx->statusChecked = true;

        if (ctx->index < 16)
            printAndLogFmt(0, "Piece %zu: first byte after %" PRId64 " ms.", ctx->index, NowMs() - ctx->startedMs);
        // The TLS session is only reachable while the transfer runs (after it, curl has parked the
        // connection and CURLINFO_TLS_SSL_PTR gives nothing).
        if (!ctx->job->tlsLogged.exchange(true))
        {
            LogTlsSession(ctx->handle);
            // CURLINFO_ACTIVESOCKET gives nothing mid-transfer in this curl; the read-ahead knows the socket.
            int sock = NetTraceCurrentSocket();
            if (sock >= 0)
                printAndLogFmt(1, "Socket receive buffer after connect: %d bytes", EffectiveRcvbuf(sock));
            else
                printAndLogFmt(1, "Socket receive buffer after connect: socket unknown");
        }
    }

    Piece *piece = ctx->piece;
    Share *sh = ctx->share;
    int64_t filled = sh->filled.load(std::memory_order_relaxed);
    int64_t avail = sh->end.load() - sh->from - filled;
    if (avail <= 0)
    {
        ctx->reachedEnd = true;
        return 0;
    }
    size_t n = (int64_t)length < avail ? length : (size_t)avail;
    memcpy(piece->data + sh->from + filled, data, n);
    sh->filled.store(filled + (int64_t)n);
    ctx->job->received.fetch_add(n);
    currentSize.fetch_add((int64_t)n, std::memory_order_relaxed); // progress = bytes received, live
    ctx->stats->bytes.fetch_add((int64_t)n, std::memory_order_relaxed);
    ctx->stats->writeCalls.fetch_add(1, std::memory_order_relaxed);
    if (n < length)
    {
        ctx->reachedEnd = true; // the rest belongs to the connection that took over
        return 0;
    }
    return length;
}

static int WorkerProgress(void *userData, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    WorkerContext *ctx = static_cast<WorkerContext *>(userData);
    return JobStopped(ctx->job) ? 1 : 0;
}

static void WaitBeforeRetry(int attempt)
{
    int waitMs = attempt * 1000 < 5000 ? attempt * 1000 : 5000;
    for (int slept = 0; slept < waitMs && !cancelDownload.load(); slept += 100)
        sceKernelUsleep(100 * 1000);
}

// Hands out the next piece once a buffer is free and the writer isn't too far behind.
// Under job->mutex: splits the slowest unfinished range of an in-progress piece (the one the writer
// waits for first) and returns the new share for the caller to download, or false.
static bool SplitForRescue(Job *job, size_t *index, Piece **pieceOut, int *shareOut)
{
    for (size_t i = job->writtenPieces; i < job->nextPiece && i < job->pieceCount; i++)
    {
        Piece &p = job->pieces[i];
        if (p.ready || p.shareCount >= kMaxShares)
            continue;
        int best = -1;
        int64_t bestLeft = 0;
        for (int k = 0; k < p.shareCount; k++)
        {
            Share &sh = p.shares[k];
            int64_t left = sh.end.load() - sh.from - sh.filled.load();
            if (left > bestLeft)
            {
                bestLeft = left;
                best = k;
            }
        }
        if (best < 0 || bestLeft < kMinRescue)
            continue;
        Share &slow = p.shares[best];
        int64_t end = slow.end.load();
        int64_t mid = (slow.from + slow.filled.load() + bestLeft / 2) & ~(int64_t)0xFFFF;
        if (mid <= slow.from + slow.filled.load() || mid >= end)
            continue;
        Share &mine = p.shares[p.shareCount];
        mine.from = mid;
        mine.filled.store(0);
        mine.end.store(end);
        p.shareCount++;
        slow.end.store(mid); // the slow connection stops at mid
        *index = i;
        *pieceOut = &p;
        *shareOut = p.shareCount - 1;
        job->rescues.fetch_add(1);
        return true;
    }
    return false;
}

static Piece *TakePiece(Job *job, size_t *index, int *share, ConnStats *stats)
{
    int64_t waitStart = 0;
    while (true)
    {
        {
            std::lock_guard<std::mutex> lock(job->mutex);

            if (JobStopped(job))
                return nullptr;

            if (job->nextPiece < job->pieceCount && !job->freeBuffers.empty())
            {
                *index = job->nextPiece++;
                Piece *piece = &job->pieces[*index];
                piece->data = job->freeBuffers.back();
                job->freeBuffers.pop_back();
                piece->shareCount = 1;
                piece->shares[0].from = 0;
                piece->shares[0].filled.store(0);
                piece->shares[0].end.store(piece->length);
                *share = 0;
                if (waitStart && stats)
                    stats->waitBufUs.fetch_add((NowMs() - waitStart) * 1000, std::memory_order_relaxed);
                return piece;
            }

            // No new piece to start (buffers all waiting for the writer, or none left): help the
            // slowest piece the writer still needs instead of idling.
            Piece *piece = nullptr;
            if (SplitForRescue(job, index, &piece, share))
            {
                if (waitStart && stats)
                    stats->waitBufUs.fetch_add((NowMs() - waitStart) * 1000, std::memory_order_relaxed);
                return piece;
            }
            if (job->nextPiece >= job->pieceCount)
                return nullptr; // nothing left worth splitting
        }

        if (!waitStart)
            waitStart = NowMs();
        sceKernelUsleep(5 * 1000);
    }
}

static void DownloadPiece(Job *job, CURL *handle, Piece *piece, size_t index, int shareIndex, ConnStats *stats)
{
    int attempt = 0;
    Share *sh = &piece->shares[shareIndex];

    while (!sh->Done() && !JobStopped(job))
    {
        int64_t filledBefore = sh->filled.load();

        WorkerContext ctx = {};
        ctx.stats = stats;
        ctx.job = job;
        ctx.piece = piece;
        ctx.share = sh;
        ctx.index = index;
        ctx.startedMs = NowMs();
        ctx.handle = handle;

        int64_t from = piece->start + sh->from + filledBefore;
        std::string range = std::to_string(from) + "-" + std::to_string(piece->start + sh->end.load() - 1);

        // Signed or short-lived redirect targets can expire: after two misses go back to the original link.
        const std::string &url = attempt >= 2 ? job->fallbackUrl : job->url;
        curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
        TlsApply(handle, url);
        curl_easy_setopt(handle, CURLOPT_RANGE, range.c_str());
        curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, WorkerWrite);
        curl_easy_setopt(handle, CURLOPT_WRITEDATA, &ctx);
        curl_easy_setopt(handle, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(handle, CURLOPT_XFERINFOFUNCTION, WorkerProgress);
        curl_easy_setopt(handle, CURLOPT_XFERINFODATA, &ctx);

        int64_t performStart = NowMs();
        CURLcode rc = curl_easy_perform(handle);
        stats->performUs.fetch_add((NowMs() - performStart) * 1000, std::memory_order_relaxed);
        long newConnections = 0;
        double appConnect = 0;
        curl_easy_getinfo(handle, CURLINFO_NUM_CONNECTS, &newConnections);
        curl_easy_getinfo(handle, CURLINFO_APPCONNECT_TIME, &appConnect);
        if (newConnections > 0)
        {
            stats->connects.fetch_add(newConnections, std::memory_order_relaxed);
            stats->handshakeUs.fetch_add((int64_t)(appConnect * 1e6), std::memory_order_relaxed);
        }

        long httpCode = 0;
        curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &httpCode);
        if (httpCode >= 400)
            downloadLastHttpError = httpCode;

        if (sh->Done() || JobStopped(job))
            break;

        // Keep retrying while each attempt makes progress; give up after kMaxRetries dry ones.
        int64_t filledNow = sh->filled.load();
        if (filledNow == filledBefore)
            job->stalls.fetch_add(1);
        attempt = filledNow > filledBefore ? 1 : attempt + 1;
        const char *reason = ctx.badResponse ? "server didn't honour the byte range" : curl_easy_strerror(rc);

        if (attempt > kMaxRetries)
        {
            std::string message = "piece " + std::to_string(index) + ": " + reason;
            FailJob(job, message.c_str());
            break;
        }

        printAndLogFmt(2, "Piece %zu interrupted (%s), retry %d...", index, reason, attempt);
        WaitBeforeRetry(attempt);
    }

    if (sh->Done())
    {
        std::lock_guard<std::mutex> lock(job->mutex);
        bool all = true;
        for (int k = 0; k < piece->shareCount && all; k++)
            all = piece->shares[k].Done();
        if (all)
            piece->ready = true;
    }
}

static std::atomic<int> s_workerSeq(0);


static void WorkerMain(Job *job)
{
    int id = s_workerSeq.fetch_add(1);
    int slot = job->nextConn.fetch_add(1);
    ConnStats *stats = &job->conn[slot < kMaxConnStats ? slot : kMaxConnStats - 1];
    NetTraceSetCurrent(&stats->net);
    if (s_options.downloadPrio)
    {
        int rc = scePthreadSetprio(scePthreadSelf(), s_options.downloadPrio);
        printAndLogFmt(0, "Connection %d: priority %d (rc 0x%08X)", id, s_options.downloadPrio, (unsigned)rc);
    }
    printAndLogFmt(0, "Connection %d: curl_easy_init...", id);
    CURL *handle = curl_easy_init();
    printAndLogFmt(0, "Connection %d: handle %p", id, (void *)handle);

    if (!handle)
        FailJob(job, "couldn't start a connection");
    else
    {
        ApplyCommonOptions(handle, job->userAgent);
        printAndLogFmt(0, "Connection %d: options set", id);

        size_t index = 0;
        int share = 0;
        int pieces = 0;
        while (Piece *piece = TakePiece(job, &index, &share, stats))
        {
            if (pieces++ == 0)
                printAndLogFmt(0, "Connection %d: first piece %zu, curl_easy_perform...", id, index);
            DownloadPiece(job, handle, piece, index, share, stats);
            if (pieces == 1)
                printAndLogFmt(0, "Connection %d: first piece %zu done (%s)", id, index,
                               piece->shares[share].Done() ? "complete" : "incomplete");
        }

        curl_easy_cleanup(handle);
        printAndLogFmt(0, "Connection %d: finished after %d pieces", id, pieces);
    }

    NetTraceSetCurrent(nullptr);
    job->runningWorkers.fetch_sub(1);
}
#pragma endregion

#pragma region Writer
static void UpdateForegroundDialog();

// Appends finished pieces in order and reports progress until every worker is done.
// Returns the number of bytes now on disk.
struct WriteTimes
{
    int64_t calls = 0, sumUs = 0, minUs = 0, maxUs = 0, bytes = 0;
};

static int64_t NowUs()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

// Writes consecutive pieces with pwritev calls of at most writeMax bytes each, straight from the
// piece buffers (no copy). Partial writes are continued.
static bool WritePieces(int fd, const std::vector<Piece *> &run, int64_t writeMax, WriteTimes &times)
{
    size_t piece = 0;
    int64_t inPiece = 0; // bytes of run[piece] already written
    while (piece < run.size())
    {
        struct iovec iov[64];
        int n = 0;
        int64_t total = 0, offset = run[piece]->start + inPiece;
        size_t p = piece;
        int64_t at = inPiece;
        while (p < run.size() && n < 64 && total < writeMax)
        {
            int64_t take = run[p]->length - at;
            if (take > writeMax - total)
                take = writeMax - total;
            iov[n].iov_base = run[p]->data + at;
            iov[n].iov_len = (size_t)take;
            n++;
            total += take;
            at += take;
            if (at >= run[p]->length)
            {
                p++;
                at = 0;
            }
        }
        int64_t t0 = NowUs();
        ssize_t w = pwritev(fd, iov, n, offset);
        int64_t us = NowUs() - t0;
        times.calls++;
        times.sumUs += us;
        times.bytes += w > 0 ? w : 0;
        if (times.calls == 1 || us < times.minUs)
            times.minUs = us;
        if (us > times.maxUs)
            times.maxUs = us;
        if (w <= 0)
            return false;
        // Advance by what was actually written.
        int64_t left = w;
        while (left > 0 && piece < run.size())
        {
            int64_t rest = run[piece]->length - inPiece;
            if (left >= rest)
            {
                left -= rest;
                piece++;
                inPiece = 0;
            }
            else
            {
                inPiece += left;
                left = 0;
            }
        }
    }
    return true;
}

static void LogConnectionStats(Job *job, int64_t *prevBytes, int64_t *prevCalls, int64_t *prevPerform, int64_t *prevWait,
                               int64_t ms, int64_t writeUs, int64_t writeBytes, int64_t writerIdleUs)
{
    static int64_t prevSel[kMaxConnStats], prevSelC[kMaxConnStats], prevRd[kMaxConnStats], prevRdC[kMaxConnStats],
        prevRdB[kMaxConnStats], prevSr[kMaxConnStats]; // writer thread only
    if (job->nextConn.load() > 0 && prevBytes[0] == 0 && prevCalls[0] == 0)
        for (int i = 0; i < kMaxConnStats; i++)
            prevSel[i] = prevSelC[i] = prevRd[i] = prevRdC[i] = prevRdB[i] = prevSr[i] = 0;
    int n = job->nextConn.load();
    if (n > kMaxConnStats)
        n = kMaxConnStats;
    std::string line;
    for (int i = 0; i < n; i++)
    {
        ConnStats &c = job->conn[i];
        int64_t b = c.bytes.load(), calls = c.writeCalls.load(), perf = c.performUs.load(), wait = c.waitBufUs.load();
        int64_t db = b - prevBytes[i], dc = calls - prevCalls[i];
        int64_t conns = c.connects.load(), hs = c.handshakeUs.load();
        int64_t sel = c.net.selectUs.load(), rd = c.net.readUs.load(), rdc = c.net.readCalls.load(), rdb = c.net.readBytes.load(),
                sr = c.net.sslReadUs.load(), selc = c.net.selectCalls.load();
        char net[320];
        snprintf(net, sizeof(net), ", select %lld%% (%lld calls, %lld answered from read-ahead), read %lld%% (%lld calls avg %lld B), ssl_read %lld%%",
                 (long long)((sel - prevSel[i]) / 10 / ms), (long long)(selc - prevSelC[i]), (long long)c.net.selectsSkipped.load(),
                 (long long)((rd - prevRd[i]) / 10 / ms),
                 (long long)(rdc - prevRdC[i]), (long long)(rdc - prevRdC[i] ? (rdb - prevRdB[i]) / (rdc - prevRdC[i]) : 0),
                 (long long)((sr - prevSr[i]) / 10 / ms));
        prevSel[i] = sel;
        prevSelC[i] = selc;
        prevRd[i] = rd;
        prevRdC[i] = rdc;
        prevRdB[i] = rdb;
        prevSr[i] = sr;
        char buf[200];
        snprintf(buf, sizeof(buf), "%s#%d %.2f MB/s %lld calls avg %lld B, curl %lld%%, buffer wait %lld%%, connections so far %lld (avg handshake %lld ms)",
                 line.empty() ? "" : "; ", i, db / 1048576.0 * 1000.0 / ms, (long long)dc, (long long)(dc ? db / dc : 0),
                 (long long)((perf - prevPerform[i]) / 10 / ms), (long long)((wait - prevWait[i]) / 10 / ms), (long long)conns,
                 (long long)(conns ? hs / conns / 1000 : 0));
        line += buf;
        line += net;
        prevBytes[i] = b;
        prevCalls[i] = calls;
        prevPerform[i] = perf;
        prevWait[i] = wait;
    }
    int freeBuffers;
    {
        std::lock_guard<std::mutex> lock(job->mutex);
        freeBuffers = (int)job->freeBuffers.size();
    }
    printAndLogFmt(1, "Connections (last %.1f s): %s", ms / 1000.0, line.c_str());
    printAndLogFmt(1, "Writer: %.1f MB written at %.1f MB/s while writing (%.1f ms per MB), idle %lld%% waiting for the next piece; "
                      "%d free piece buffers",
                   writeBytes / 1048576.0, writeUs > 0 ? writeBytes / 1048576.0 * 1e6 / writeUs : 0.0,
                   writeBytes > 0 ? writeUs / 1000.0 / (writeBytes / 1048576.0) : 0.0, (long long)(writerIdleUs / 10 / ms), freeBuffers);
}

static int64_t RunWriter(Job *job, int fd, int64_t base)
{
    int64_t onDisk = base;
    int64_t lastSample = NowMs(), lastBytes = job->received.load();
    double smoothed = 0.0;
    int64_t statsAt = NowMs(), writeUs = 0, writeBytes = 0, idleUs = 0;
    int64_t secondAt = NowMs(), secondBytes = job->received.load(), secondWriteUs = 0, writeUsTotal = 0;
    int64_t secondConnBytes[kMaxConnStats] = {0};
    int64_t prevBytes[kMaxConnStats] = {0}, prevCalls[kMaxConnStats] = {0}, prevPerform[kMaxConnStats] = {0},
            prevWait[kMaxConnStats] = {0};

    WriteTimes times;
    const int64_t writeMax = s_options.writeMax;
    while (true)
    {
        // The run of consecutive finished pieces at the head, up to write_mb bytes (at least one).
        std::vector<Piece *> run;
        bool finished = false;
        {
            std::lock_guard<std::mutex> lock(job->mutex);
            int64_t bytesInRun = 0;
            for (size_t i = job->writtenPieces; i < job->pieceCount && !job->failed.load(); i++)
            {
                Piece &p = job->pieces[i];
                if (!p.ready || (!run.empty() && bytesInRun + p.length > writeMax))
                    break;
                run.push_back(&p);
                bytesInRun += p.length;
            }
            if (run.empty())
                finished = job->runningWorkers.load() == 0;
        }

        if (finished)
            break;
        if (run.empty())
        {
            sceKernelUsleep(5 * 1000);
            idleUs += 5000;
        }

        if (!run.empty() && !job->failed.load())
        {
            int64_t writeStart = NowMs();
            bool wrote = WritePieces(fd, run, writeMax, times);
            writeUs += (NowMs() - writeStart) * 1000;
            writeUsTotal += (NowMs() - writeStart) * 1000;
            for (Piece *p : run)
                writeBytes += p->length;
            if (!wrote)
                FailJob(job, "couldn't write to disk (is there enough free space?)");
            else
            {
                onDisk = run.back()->start + run.back()->length;

                std::lock_guard<std::mutex> lock(job->mutex);
                for (Piece *p : run)
                {
                    job->freeBuffers.push_back(p->data);
                    p->data = nullptr;
                }
                job->writtenPieces += run.size();
            }
        }

        int64_t now = NowMs(), bytes = job->received.load();
        if (now - statsAt >= 5000)
        {
            LogConnectionStats(job, prevBytes, prevCalls, prevPerform, prevWait, now - statsAt, writeUs, writeBytes, idleUs);
            if (times.calls)
                printAndLogFmt(1, "Writer syscalls: %lld pwritev, avg %.1f ms (min %.1f, max %.1f), %.1f MB per call",
                               (long long)times.calls, times.sumUs / 1000.0 / times.calls, times.minUs / 1000.0, times.maxUs / 1000.0,
                               times.bytes / 1048576.0 / times.calls);
            times = WriteTimes();
            statsAt = now;
            writeUs = writeBytes = idleUs = 0;
        }
        downloadProgress = (int)(bytes * 100 / totalFileSize);

        if (now - secondAt >= 1000)
        {
            // One compact line per second, to see stalls shorter than the 5 s windows.
            int conns = job->nextConn.load();
            if (conns > kMaxConnStats)
                conns = kMaxConnStats;
            int active = 0;
            for (int i = 0; i < conns; i++)
            {
                int64_t b = job->conn[i].bytes.load();
                if (b != secondConnBytes[i])
                    active++;
                secondConnBytes[i] = b;
            }
            int freeBuffers;
            {
                std::lock_guard<std::mutex> lock(job->mutex);
                freeBuffers = (int)job->freeBuffers.size();
            }
            printAndLogFmt(1, "1s: %.1f MB received, %d/%d connections receiving, writer busy %lld ms, %d free buffers, %d rescues",
                           (bytes - secondBytes) / 1048576.0, active, conns, (long long)(writeUsTotal - secondWriteUs) / 1000,
                           freeBuffers, job->rescues.load());
            secondBytes = bytes;
            secondWriteUs = writeUsTotal;
            secondAt = now;
        }

        if (now - lastSample >= 250)
        {
            // Speed of received bytes, exponentially smoothed with a ~2 s time constant.
            double dt = (double)(now - lastSample);
            double instant = (double)(bytes - lastBytes) * 1000.0 / dt;
            double alpha = 1.0 - exp(-dt / 2000.0);
            smoothed = smoothed == 0.0 ? instant : smoothed + (instant - smoothed) * alpha;
            downloadSpeedBps = (int64_t)smoothed;
            lastSample = now;
            lastBytes = bytes;
            UpdateForegroundDialog();
        }
    }

    return onDisk;
}

static bool DownloadPieces(const char *url, const ProbeResult &probe, const std::string &userAgent,
                           int fd, int64_t base, int64_t *onDisk, int *stallsOut)
{
    Job job;
    job.url = probe.effectiveUrl.empty() ? std::string(url) : probe.effectiveUrl;
    job.fallbackUrl = url;
    job.userAgent = userAgent;
    const int64_t pieceSize = s_options.pieceSize;
    job.pieceCount = (size_t)((probe.size - base + pieceSize - 1) / pieceSize);
    job.pieces.reset(new Piece[job.pieceCount]);
    job.received.store(base);

    for (size_t i = 0; i < job.pieceCount; i++)
    {
        job.pieces[i].start = base + (int64_t)i * pieceSize;
        int64_t remaining = probe.size - job.pieces[i].start;
        job.pieces[i].length = remaining < pieceSize ? remaining : pieceSize;
    }

    int connections = GetDownloadConnections();
    if ((size_t)connections > job.pieceCount)
        connections = (int)job.pieceCount;
    downloadUsedRanges = true;
    downloadConnectionsInUse = connections;

    // Twice the connections, so a slow piece at the head doesn't leave every connection waiting
    // for a buffer; bounded by free flexible memory minus 96 MB of headroom (covers, curl, the UI).
    // With CATEGORY "gde" (GPU renderer) the app has ~245 MB flexible free after start-up instead of
    // ~410, so the cap is what decides at 20-24 connections. Fewer buffers than connections only
    // makes connections wait for one; never below 2.
    const int64_t kHeadroomMb = 96;
    int want = connections * 2 > connections + kExtraPieces ? connections * 2 : connections + kExtraPieces;
    int wanted = want;
    int64_t freeMb = (int64_t)FlexibleMemoryFreeMb();
    int64_t fit = -1;
    if (freeMb > 0)
    {
        fit = (freeMb - kHeadroomMb) * 1024 * 1024 / pieceSize;
        if (fit < wanted)
            wanted = fit > 2 ? (int)fit : 2;
    }
    for (int i = 0; i < wanted; i++)
    {
        char *buffer = static_cast<char *>(malloc(pieceSize));
        if (!buffer)
            break;
        job.freeBuffers.push_back(buffer);
    }

    size_t bufferCount = job.freeBuffers.size();
    printAndLogFmt(1, "Piece buffers: %zu of %d wanted for %d connections, %" PRId64 " MB each (flexible free before %" PRId64
                      " MB, fit %" PRId64 " with %" PRId64 " MB headroom; after %zu MB)%s",
                   bufferCount, want, connections, pieceSize >> 20, freeMb, fit, kHeadroomMb, FlexibleMemoryFreeMb(),
                   bufferCount < (size_t)want ? " - capped by memory" : "");

    if (job.freeBuffers.empty())
    {
        printAndLogFmt(3, "Not enough memory for the download buffers.");
        *onDisk = base;
        return false;
    }

    int64_t jobStartMs = NowMs();
    s_rcvbufLogged = false;
    unsigned long heapLocks0 = LibcHeapLockCount(), heapWaits0 = LibcHeapLockContended();
    unsigned long batches0 = LibcHeapBatches(), poolWaits0 = LibcHeapPoolWaits();
    AllocCounters alloc0;
    AllocCountersRead(&alloc0);
    printAndLogFmt(1, "Downloading %" PRId64 " bytes with %d connections (resuming at %" PRId64 ").",
                   probe.size, connections, base);

    std::vector<ThreadHandle> workers(connections);
    int started = 0;
    job.runningWorkers.store(connections);
    for (int i = 0; i < connections; i++)
    {
        Job *jobPtr = &job;
        if (StartJoinableThread(workers[i], "download connection", [jobPtr]() { WorkerMain(jobPtr); }))
            started++;
        else
            job.runningWorkers.fetch_sub(1);
    }
    if (started == 0)
        FailJob(&job, "couldn't start any download thread");

    printAndLogFmt(0, "Started %d connections.", connections);

    // The writer is the one serial step: run it above the connections while the download lasts.
    int oldPrio = 0;
    bool prioSet = false;
    if (s_options.writerPrio && scePthreadGetprio(scePthreadSelf(), &oldPrio) == 0 && oldPrio != s_options.writerPrio)
    {
        int rc = scePthreadSetprio(scePthreadSelf(), s_options.writerPrio);
        prioSet = rc == 0;
        printAndLogFmt(1, "Writer priority %d -> %d (rc 0x%08X), writes of up to %lld MB", oldPrio, s_options.writerPrio,
                       (unsigned)rc, (long long)(s_options.writeMax >> 20));
    }
    *onDisk = RunWriter(&job, fd, base);
    if (prioSet)
        scePthreadSetprio(scePthreadSelf(), oldPrio);

    for (auto &worker : workers)
        JoinThread(worker);

    if (stallsOut)
        *stallsOut = job.stalls.load();

    for (char *buffer : job.freeBuffers)
        free(buffer);
    for (size_t i = 0; i < job.pieceCount; i++)
        free(job.pieces[i].data);

    int64_t jobMs = NowMs() - jobStartMs;
    double mb = (double)(*onDisk - base) / (1024.0 * 1024.0);
    printAndLogFmt(1, "Download stats (%s): %.1f MB in %.1f s = %.2f MB/s average, %d connections, %zu piece buffers, %d rescues "
                      "(slow ranges split); musl lock taken %lu times, %lu of them waiting; cache refills from musl %lu, pool lock waits %lu.",
                   cancelDownload.load() ? "cancelled" : job.failed.load() ? "failed" : "finished", mb, jobMs / 1000.0,
                   jobMs > 0 ? mb * 1000.0 / jobMs : 0.0, connections, bufferCount, job.rescues.load(), LibcHeapLockCount() - heapLocks0,
                   LibcHeapLockContended() - heapWaits0, LibcHeapBatches() - batches0, LibcHeapPoolWaits() - poolWaits0);
    {
        // Who allocates during a download: per thread name and per size.
        AllocCounters alloc1;
        AllocCountersRead(&alloc1);
        unsigned long total = 0;
        std::string byName, bySize;
        for (int i = 0; i < kAllocNameSlots; i++)
        {
            unsigned long d = alloc1.byName[i] - alloc0.byName[i];
            total += d;
            if (d)
                byName += std::string(byName.empty() ? "" : ", ") + (i == kAllocNameSlots - 1 ? "unregistered" : ThreadNameByIndex(i)) +
                          " " + std::to_string(d);
        }
        static const char *kBuckets[kAllocSizeBuckets] = {"<=16", "<=64", "<=256", "<=1K", "<=4K", "<=16K", "<=64K", "<=1M", ">1M"};
        for (int i = 0; i < kAllocSizeBuckets; i++)
        {
            unsigned long d = alloc1.bySize[i] - alloc0.bySize[i];
            if (d)
                bySize += std::string(bySize.empty() ? "" : ", ") + kBuckets[i] + " " + std::to_string(d);
        }
        printAndLogFmt(1, "Allocations during the download: %lu (%.0f/s); by thread: %s; by size: %s", total,
                       jobMs > 0 ? total * 1000.0 / jobMs : 0.0, byName.c_str(), bySize.c_str());
        printAndLogFmt(1, "Most frequent malloc callers in the connections (1/1000 sampled, ELF address): %s",
                       LibcTopAllocCallers(5).c_str());
    }

    return !job.failed.load() && !cancelDownload.load() && *onDisk == probe.size;
}
#pragma endregion

#pragma region Single stream
// For servers without byte-range support: one connection, whole file, no resume.
struct StreamContext
{
    int fd;
    char *buffer;
    size_t used;
    int64_t offset;
    int64_t lastSample;
    int64_t lastBytes;
    bool writeError;
};

static bool FlushStream(StreamContext *ctx)
{
    size_t written = 0;
    while (written < ctx->used)
    {
        ssize_t n = pwrite(ctx->fd, ctx->buffer + written, ctx->used - written, ctx->offset + written);
        if (n <= 0)
            return false;
        written += n;
    }
    ctx->offset += ctx->used;
    ctx->used = 0;
    return true;
}

static size_t StreamWrite(char *data, size_t size, size_t count, void *userData)
{
    StreamContext *ctx = static_cast<StreamContext *>(userData);
    size_t length = size * count;

    if (cancelDownload.load())
        return 0;

    size_t copied = 0;
    while (copied < length)
    {
        size_t room = kWriteBufferSize - ctx->used;
        size_t take = length - copied < room ? length - copied : room;
        memcpy(ctx->buffer + ctx->used, data + copied, take);
        ctx->used += take;
        copied += take;

        if (ctx->used == kWriteBufferSize && !FlushStream(ctx))
        {
            ctx->writeError = true;
            return 0;
        }
    }

    currentSize = ctx->offset + ctx->used;
    if (totalFileSize > 0)
        downloadProgress = (int)(currentSize * 100 / totalFileSize);
    return length;
}

static int StreamProgress(void *userData, curl_off_t total, curl_off_t, curl_off_t, curl_off_t)
{
    StreamContext *ctx = static_cast<StreamContext *>(userData);
    if (total > 0)
        totalFileSize = total;

    int64_t now = NowMs();
    if (now - ctx->lastSample >= 500)
    {
        downloadSpeedBps = (currentSize.load() - ctx->lastBytes) * 1000 / (now - ctx->lastSample);
        ctx->lastBytes = currentSize.load();
        ctx->lastSample = now;
    }
    return cancelDownload.load() ? 1 : 0;
}

static CURLcode DownloadSingleStream(const char *url, const std::string &userAgent, int fd, int64_t knownSize, bool *writeError)
{
    StreamContext ctx = {};
    ctx.fd = fd;
    ctx.buffer = static_cast<char *>(malloc(kWriteBufferSize));
    if (!ctx.buffer)
        return CURLE_OUT_OF_MEMORY;

    CURL *handle = curl_easy_init();
    if (!handle)
    {
        free(ctx.buffer);
        return CURLE_FAILED_INIT;
    }

    totalFileSize = knownSize > 0 ? knownSize : 0;

    ApplyCommonOptions(handle, userAgent);
    curl_easy_setopt(handle, CURLOPT_URL, url);
    TlsApply(handle, url);
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, StreamWrite);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(handle, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(handle, CURLOPT_XFERINFOFUNCTION, StreamProgress);
    curl_easy_setopt(handle, CURLOPT_XFERINFODATA, &ctx);
    ctx.lastSample = NowMs();

    CURLcode rc = curl_easy_perform(handle);
    long httpCode = 0;
    curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &httpCode);
    if (httpCode >= 400)
        downloadLastHttpError = httpCode;
    if (!FlushStream(&ctx))
        ctx.writeError = true;

    *writeError = ctx.writeError;

    curl_easy_cleanup(handle);
    free(ctx.buffer);
    return rc;
}
#pragma endregion

static void UpdateForegroundDialog()
{
    // The V2 UI polls the atomics itself; nothing to push here.
}

// Runs the whole download on the calling thread (the V2 task worker). Returns true when the
// file is complete at pathWithFile.
bool BeginDownload(const char *url, const char *pathWithFile)
{
    ResetDownloadState();
    downloadActive.store(true);
    downloadStartMs.store(NowMs());

    EnsureCurlGlobalInit();

    if (!url || !pathWithFile)
    {
        printAndLogFmt(3, "Download URL or path is null.");
        downloadErrorOccured = true;
        hasDownloadCompleted = true;
        downloadActive.store(false);
        return false;
    }

    std::string finalPath(pathWithFile);
    std::string resumePath = finalPath + ".resume";
    std::string userAgent = "UnityOrbisBridge | FW: " + std::string(GetFWVersion());

    // Left by an earlier build of this downloader that wrote out of order; its
    // ".resume" isn't a plain prefix, so it can't be trusted.
    std::string legacyParts = resumePath + ".parts";
    if (access(legacyParts.c_str(), F_OK) == 0)
    {
        unlink(legacyParts.c_str());
        unlink(resumePath.c_str());
    }

    LoadDownloadOptions();
    std::string testUrl;
    if (s_options.httpTest && strncmp(url, "https://", 8) == 0)
    {
        testUrl = "http://" + std::string(url + 8);
        url = testUrl.c_str();
        printAndLogFmt(1, "http_test=1: downloading over plain HTTP: %s", url);
    }
    if (s_options.uiPrio)
        SetUiThreadPriority(s_options.uiPrio);
    NetTraceSetReadAhead(s_options.readAhead);
    printAndLogFmt(1, "Socket read-ahead: %s", s_options.readAhead ? "64 KB" : "off");

    int64_t probeStart = NowMs();
    ProbeResult probe = ProbeUrl(url, userAgent);
    printAndLogFmt(0, "Probe (%" PRId64 " ms): ok=%d ranges=%d size=%" PRId64 " url=%s", NowMs() - probeStart, probe.ok, probe.ranges, probe.size, probe.effectiveUrl.c_str());
    bool ok = false;
    int stalls = 0;

    std::string host = HostFromUrl(probe.effectiveUrl.empty() ? std::string(url) : probe.effectiveUrl);
    HostProfile profile;
    bool adaptive = probe.ok && probe.ranges && probe.size >= kAdaptiveMinSize && !host.empty();
    if (adaptive)
    {
        profile = LoadHostProfile(host);
        if (!s_options.manualConnections)
            s_options.connections = kConnSteps[profile.connIdx];
        if (!s_options.manualRcvbuf)
        {
            s_options.socketBuffer = kRcvStepsKb[profile.rcvIdx] * 1024;
            s_socketBufferBytes.store(s_options.socketBuffer);
        }
            printAndLogFmt(0, "Host %s: connections=%d rcvbuf_kb=%d trial=%d%s%s", host.c_str(),
                       s_options.connections, s_options.socketBuffer / 1024, profile.trial,
                       s_options.manualConnections ? " (connections manual)" : "",
                       s_options.manualRcvbuf ? " (rcvbuf manual)" : "");
    }

    int fd = probe.ok ? open(resumePath.c_str(), O_RDWR | O_CREAT, 0666) : -1;
    if (probe.ok && fd < 0)
        printAndLogFmt(3, "Failed to open \"%s\" for writing.", resumePath.c_str());

    if (fd >= 0 && probe.ranges)
    {
        int64_t base = FdSize(fd); // not fstat: the toolchain's struct stat doesn't match the kernel's
        if (base < 0)
            base = 0;
        // A ".resume" as large as the file is what the old out-of-order downloader
        // leaves if it was killed mid-way (a sparse file full of holes): redo it.
        if (base >= probe.size)
        {
            printAndLogFmt(2, "Resume file is suspiciously complete, starting over.");
            base = 0;
        }
        ftruncate(fd, base);

        totalFileSize = probe.size;
        currentSize = base;

        int64_t onDisk = base;
        int64_t started = NowMs();
        ok = base == probe.size || DownloadPieces(url, probe, userAgent, fd, base, &onDisk, &stalls);
        currentSize = onDisk;

        if (adaptive && !cancelDownload.load() && probe.size - base >= kAdaptiveMinSize)
        {
            UpdateHostProfile(profile, onDisk - base, NowMs() - started, stalls, !ok);
            SaveHostProfile(profile);
        }
    }
    else if (fd >= 0)
    {
        printAndLogFmt(2, "Server doesn't support byte ranges, using a single connection.");
        downloadConnectionsInUse = 1;

        ftruncate(fd, 0);
        bool writeError = false;
        CURLcode rc = DownloadSingleStream(url, userAgent, fd, probe.size, &writeError);

        if (writeError)
            printAndLogFmt(3, "Couldn't write to disk (is there enough free space?)");
        else if (rc != CURLE_OK && !cancelDownload.load())
            printAndLogFmt(3, "Download failed with error: %s", curl_easy_strerror(rc));

        ok = rc == CURLE_OK && !writeError && !cancelDownload.load();
    }

    if (fd >= 0)
        close(fd);

    if (ok)
    {
        downloadProgress = 100;

        if (rename(resumePath.c_str(), finalPath.c_str()) != 0)
        {
            printAndLogFmt(3, "Failed to rename resume file to final filename.");
            downloadErrorOccured = true;
        }
        else
            printAndLogFmt(1, "The download (%s) completed and has been saved to \"%s\".", url, finalPath.c_str());
    }
    else if (cancelDownload.load())
        printAndLogFmt(1, "Download cancelled; partial file kept for resuming.");
    else
        downloadErrorOccured = true;

    downloadSpeedBps = 0;
    hasDownloadCompleted = true;
    downloadActive.store(false);
    return ok && !downloadErrorOccured.load();
}
