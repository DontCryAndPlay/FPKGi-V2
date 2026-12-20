// Trailer player (see video.hpp).
#include "video.hpp"
#include "arena.hpp"
#include "pacer.hpp"
#include "streamcopy.hpp"
#include "video_size.hpp"
#include "log.hpp"
#include "sandbox.hpp"
#include "threads.hpp"
#include "util.hpp"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <stdlib.h>
#include <string.h>
#include <vector>

#ifndef HOST_SMOKE
#include "gnm_video.hpp"
#include "ownplayer.hpp"
#include "download.hpp"
#include "http.hpp"
#include "render.hpp"
#include "system.hpp"
#include "tasks.hpp"

#include <map>
#include <set>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <orbis/AudioOut.h>
#include <orbis/Sysmodule.h>
#include <orbis/libkernel.h>
#include <stdlib.h>
#endif

namespace
{
std::mutex s_lock;
std::atomic<int> s_state(VIDEO_IDLE);
std::string s_error;
int64_t s_durationMs = 0;

void SetError(const std::string &why)
{
    {
        std::lock_guard<std::mutex> lock(s_lock);
        s_error = why;
    }
    s_state = VIDEO_ERROR;
    LogFmt(LOG_ERROR, "Video: %s", why.c_str());
}
} // namespace

std::string VideoError()
{
    std::lock_guard<std::mutex> lock(s_lock);
    return s_error;
}

VideoState VideoGetState()
{
    return (VideoState)s_state.load();
}

int64_t VideoDurationMs()
{
    return s_durationMs;
}

#ifdef HOST_SMOKE
// ---- host: colour bars with a moving white column, a frame per 1/30 s ----
namespace
{
int64_t s_startMs = 0, s_pausedAt = -1, s_offsetMs = 0, s_lastFrame = -1;
std::vector<uint8_t> s_frame;
const int kW = 640, kH = 360, kAlignedH = 368;

int64_t Clock()
{
    return (s_pausedAt >= 0 ? s_pausedAt : NowMs()) - s_startMs + s_offsetMs;
}
} // namespace

bool VideoZeroCopyProbe(SDL_Renderer *)
{
    return false;
}

void VideoZeroCopyDisable()
{
}

int VideoLoadPercent()
{
    return -1;
}

bool VideoCloseStuck()
{
    return false;
}

void VideoCounters(int *decoded, int *lateDropped)
{
    *decoded = (int)(s_lastFrame > 0 ? s_lastFrame : 0);
    *lateDropped = 0;
}

bool VideoBuffering(int *)
{
    return false;
}

bool VideoOpen(const std::string &url, uint64_t, double durationSec, int, int)
{
    LogFmt(LOG_INFO, "Video (host stub): %s", url.c_str());
    s_durationMs = durationSec > 0 ? (int64_t)(durationSec * 1000) : 60000;
    s_startMs = NowMs();
    s_pausedAt = -1;
    s_offsetMs = 0;
    s_lastFrame = -1;
    s_frame.assign((size_t)kW * kAlignedH * 3 / 2, 0);
    s_state = VIDEO_PLAYING;
    return true;
}

void VideoClose()
{
    std::vector<uint8_t>().swap(s_frame);
    s_state = VIDEO_IDLE;
}

VideoFrameResult VideoFrameAt(int64_t, VideoFrame &f)
{
    if (s_state != VIDEO_PLAYING && s_state != VIDEO_PAUSED)
        return VF_NONE;
    int64_t t = Clock();
    if (t >= s_durationMs)
    {
        s_state = VIDEO_ENDED;
        return VF_REPEAT;
    }
    int64_t n = t / 33;
    if (n == s_lastFrame)
        return VF_REPEAT;
    s_lastFrame = n;
    // BT.709 limited-range bars: white, yellow, cyan, green, magenta, red, blue, black.
    static const uint8_t bars[8][3] = {{235, 128, 128}, {219, 16, 138}, {188, 154, 16}, {173, 42, 26},
                                       {78, 214, 230},  {63, 102, 240}, {32, 240, 118}, {16, 128, 128}};
    uint8_t *y = s_frame.data(), *uv = y + (size_t)kW * kAlignedH;
    int moving = (int)((t / 10) % kW);
    for (int row = 0; row < kH; row++)
        for (int x = 0; x < kW; x++)
        {
            const uint8_t *b = bars[x * 8 / kW];
            bool mark = row > kH * 3 / 4 && abs(x - moving) < 6;
            y[(size_t)row * kW + x] = mark ? 235 : b[0];
            if (row % 2 == 0 && x % 2 == 0)
            {
                uv[(size_t)(row / 2) * kW + x] = mark ? 128 : b[1];
                uv[(size_t)(row / 2) * kW + x + 1] = mark ? 128 : b[2];
            }
        }
    f.y = y;
    f.uv = uv;
    f.pitch = kW;
    f.alignedH = kAlignedH;
    f.w = kW;
    f.h = kH;
    f.bt709 = true;
    f.fullRange = false;
    return VF_NEW;
}

void VideoPacingStats(int *shown, int *repeats, int *drops)
{
    *shown = *repeats = *drops = 0;
}

void VideoFrameDone() {}

void VideoTogglePause()
{
    if (s_state == VIDEO_PLAYING)
    {
        s_pausedAt = NowMs();
        s_state = VIDEO_PAUSED;
    }
    else if (s_state == VIDEO_PAUSED)
    {
        s_startMs += NowMs() - s_pausedAt;
        s_pausedAt = -1;
        s_state = VIDEO_PLAYING;
    }
}

void VideoSeek(int deltaMs)
{
    int64_t t = Clock() + deltaMs;
    if (t < 0)
        t = 0;
    s_offsetMs += t - Clock();
    s_lastFrame = -1;
}

int64_t VideoPositionMs()
{
    int64_t t = Clock();
    return t < 0 ? 0 : t > s_durationMs ? s_durationMs : t;
}
#else
// ---- console: AvPlayer ----
namespace
{
// libSceAvPlayer's structures (layouts as documented by the shadPS4 project, GPL-2.0-or-later).
struct AvMemAllocator
{
    void *object;
    void *(*allocate)(void *, uint32_t align, uint32_t size);
    void (*deallocate)(void *, void *mem);
    void *(*allocateTexture)(void *, uint32_t align, uint32_t size);
    void (*deallocateTexture)(void *, void *mem);
};
struct AvFileReplacement
{
    void *object;
    int (*open)(void *, const char *name);
    int (*close)(void *);
    int (*readOffset)(void *, uint8_t *buf, uint64_t pos, uint32_t len);
    uint64_t (*size)(void *);
};
struct AvEventReplacement
{
    void *object;
    void (*event)(void *, int32_t eventId, int32_t sourceId, void *data);
};
// SceAvPlayerInitDataEx (layout observed on the console's firmware): the same callbacks plus a priority and an affinity per player thread.
struct AvInitDataEx
{
    size_t thisSize;
    AvMemAllocator memory;
    AvFileReplacement file;
    AvEventReplacement events;
    const char *defaultLanguage;
    uint32_t debugLevel;
    uint32_t audioDecoderPriority, audioDecoderAffinity;
    uint32_t videoDecoderPriority, videoDecoderAffinity;
    uint32_t demuxerPriority, demuxerAffinity;
    uint32_t controllerPriority, controllerAffinity;
    uint32_t httpStreamingPriority, httpStreamingAffinity;
    uint32_t fileStreamingPriority, fileStreamingAffinity;
    int32_t videoFramebuffers;
    bool autoStart;
    uint8_t reserved[3];
};
static_assert(sizeof(AvInitDataEx) == 176, "SceAvPlayerInitDataEx is 176 bytes");

struct AvInitData
{
    AvMemAllocator memory;
    AvFileReplacement file;
    AvEventReplacement events;
    uint32_t debugLevel;
    uint32_t basePriority;
    int32_t videoFramebuffers;
    bool autoStart;
    uint8_t reserved[3];
    const char *defaultLanguage;
};
struct AvVideoEx
{
    uint32_t width, height;
    float aspect;
    uint8_t language[4];
    uint32_t framerate;
    uint32_t cropLeft, cropRight, cropTop, cropBottom;
    uint32_t pitch;
    uint8_t lumaBits, chromaBits;
    bool fullRange;
    uint8_t reserved[37];
};
struct AvAudioEx
{
    uint16_t channels;
    uint8_t reserved[2];
    uint32_t sampleRate;
    uint32_t size;
    uint8_t language[4];
    uint8_t reserved1[64];
};
struct AvFrameInfoEx
{
    void *data;
    uint8_t reserved[4];
    uint64_t timestamp;
    union
    {
        AvVideoEx video;
        AvAudioEx audio;
        uint8_t raw[80];
    } details;
};
struct AvAudio
{
    uint16_t channels;
    uint8_t reserved[2];
    uint32_t sampleRate;
    uint32_t size;
    uint8_t language[4];
};
struct AvFrameInfo
{
    uint8_t *data;
    uint8_t reserved[4];
    uint64_t timestamp;
    union
    {
        AvAudio audio;
        uint8_t raw[16];
    } details;
};
struct AvStreamInfo
{
    uint32_t type; // 0 video, 1 audio, 2 timed text
    uint8_t reserved[4];
    union
    {
        struct
        {
            uint16_t channels;
            uint8_t reserved[2];
            uint32_t sampleRate;
            uint32_t size;
            uint8_t language[4];
        } audio;
        struct
        {
            uint32_t width, height;
            float aspect;
            uint8_t language[4];
        } video;
        uint8_t raw[16];
    } details;
    uint64_t duration; // ms
    uint64_t startTime;
};
static_assert(sizeof(AvStreamInfo) == 40, "SceAvPlayerStreamInfo layout");
static_assert(sizeof(AvInitData) == 120, "SceAvPlayerInitData layout");
static_assert(sizeof(AvFrameInfoEx) == 104, "SceAvPlayerFrameInfoEx layout");
static_assert(sizeof(AvFrameInfo) == 40, "SceAvPlayerFrameInfo layout");

typedef void *(*FnInit)(AvInitData *);
typedef int (*FnInitEx)(const AvInitDataEx *, void **player);
typedef int (*FnAddSource)(void *, const char *);
typedef bool (*FnGetVideoEx)(void *, AvFrameInfoEx *);
typedef bool (*FnGetAudio)(void *, AvFrameInfo *);
typedef int (*FnHandle)(void *);
typedef bool (*FnIsActive)(void *);
typedef uint64_t (*FnCurrentTime)(void *);
typedef int (*FnJump)(void *, uint64_t);
typedef int (*FnStreamCount)(void *);
typedef int (*FnGetStreamInfo)(void *, uint32_t, AvStreamInfo *);
typedef int (*FnEnableStream)(void *, uint32_t);
typedef int (*FnSetSync)(void *, int);
typedef int (*FnPostInit)(void *, void *);

struct AvApi
{
    FnInit init = nullptr;
    FnInitEx initEx = nullptr; // sceAvPlayerInitEx, optional
    FnAddSource addSource = nullptr;
    FnGetVideoEx getVideoEx = nullptr;
    FnGetAudio getAudio = nullptr;
    FnHandle start = nullptr, stop = nullptr, pause = nullptr, resume = nullptr, close = nullptr;
    FnIsActive isActive = nullptr;
    FnCurrentTime currentTime = nullptr;
    FnJump jump = nullptr;
    FnStreamCount streamCount = nullptr;
    FnGetStreamInfo getStreamInfo = nullptr;
    FnEnableStream enableStream = nullptr;
    FnSetSync setSync = nullptr; // sceAvPlayerSetAvSyncMode(player, 0 default / 1 none), optional
    FnPostInit postInit = nullptr; // sceAvPlayerPostInit(player, SceAvPlayerPostInitData *), optional
    bool tried = false, ok = false;
} av;

// avplayer_own=1: our own player (ownplayer.hpp) behind the same calls; AvPlayer's table is kept to go back to it.
AvApi s_avReal;
bool s_avRealSaved = false;
bool s_own = false;

void *OwnInit(AvInitData *d)
{
    OwnPlayer::Io io;
    io.fileObject = d->file.object;
    io.readOffset = d->file.readOffset;
    io.size = d->file.size;
    io.memObject = d->memory.object;
    io.allocTexture = d->memory.allocateTexture;
    io.freeTexture = d->memory.deallocateTexture;
    io.eventObject = d->events.object;
    io.event = d->events.event;
    return OwnPlayer::Create(io);
}

bool OwnGetVideo(void *h, AvFrameInfoEx *fi)
{
    OwnPlayer::Frame f;
    if (!OwnPlayer::GetVideo(h, f))
        return false;
    memset(fi, 0, sizeof(*fi));
    fi->data = f.data;
    fi->timestamp = f.ptsMs;
    AvVideoEx &v = fi->details.video;
    v.width = f.width;
    v.height = f.height;
    v.pitch = f.pitch;
    v.cropRight = f.cropRight;
    v.cropBottom = f.cropBottom;
    v.aspect = 1.0f;
    v.framerate = 60;
    v.lumaBits = v.chromaBits = 8;
    v.fullRange = f.fullRange;
    return true;
}

bool OwnGetAudio(void *h, AvFrameInfo *fi)
{
    OwnPlayer::Audio a;
    if (!OwnPlayer::GetAudio(h, a))
        return false;
    memset(fi, 0, sizeof(*fi));
    fi->data = (uint8_t *)a.pcm;
    fi->timestamp = a.ptsMs;
    fi->details.audio.channels = (uint16_t)a.channels;
    fi->details.audio.sampleRate = a.sampleRate;
    fi->details.audio.size = a.frames * a.channels * 2;
    return true;
}

int OwnSetSync(void *, int)
{
    return 0;
}

int OwnStreamCount(void *h)
{
    return OwnPlayer::HasAudio(h) ? 2 : 1;
}

int OwnStreamInfo(void *h, uint32_t i, AvStreamInfo *si)
{
    if (i == 1 && OwnPlayer::HasAudio(h))
    {
        memset(si, 0, sizeof(*si));
        si->type = 1;
        si->details.audio.channels = 2;
        si->details.audio.sampleRate = 48000;
        return 0;
    }
    if (i != 0)
        return -1;
    memset(si, 0, sizeof(*si));
    si->type = 0;
    OwnPlayer::StreamInfo(h, &si->details.video.width, &si->details.video.height, &si->duration);
    si->details.video.aspect = 1.0f;
    return 0;
}

int OwnEnableStream(void *, uint32_t)
{
    return 0;
}

AvApi OwnApi()
{
    AvApi a;
    a.init = OwnInit;
    a.initEx = nullptr;
    a.addSource = OwnPlayer::AddSource;
    a.getVideoEx = OwnGetVideo;
    a.getAudio = OwnGetAudio;
    a.start = OwnPlayer::Start;
    a.stop = OwnPlayer::Stop;
    a.pause = OwnPlayer::Pause;
    a.resume = OwnPlayer::Resume;
    a.close = OwnPlayer::Close;
    a.isActive = OwnPlayer::IsActive;
    a.currentTime = OwnPlayer::CurrentTime;
    a.jump = OwnPlayer::Jump;
    a.streamCount = OwnStreamCount;
    a.getStreamInfo = OwnStreamInfo;
    a.enableStream = OwnEnableStream;
    a.setSync = OwnSetSync;
    a.postInit = nullptr;
    a.tried = a.ok = true;
    return a;
}

bool ResolveAvPlayer()
{
    if (av.tried)
        return av.ok;
    av.tried = true;
    // The player's audio decoder needs libSceAudiodec (AAC: the CPU M4AAC backend) in the process: without it
    // "sceAudiodecInitLibrary" fails, the audio stream can't be enabled and the player stops (klog). Loaded before the player.
    static const struct
    {
        OrbisSysModule id;
        const char *name;
    } kDecoders[] = {{ORBIS_SYSMODULE_AUDIODEC, "AUDIODEC"},
                     {ORBIS_SYSMODULE_AUDIODEC_CPU, "AUDIODEC_CPU"},
                     {ORBIS_SYSMODULE_AUDIODEC_CPU_M4AAC, "AUDIODEC_CPU_M4AAC"}};
    // The AAC decoder of libSceAudiodec runs on the audio job manager (libSceAjm): loaded first, like the PS5 order noted by emulator
    // projects (Ajm before Audiodec); the result is logged to see whether the file exists on this firmware.
    LogFmt(LOG_INFO, "Video: libSceAjm.sprx -> 0x%08X", (unsigned)sceKernelLoadStartModule("/system/common/lib/libSceAjm.sprx", 0, 0, 0, 0, 0));
    for (const auto &m : kDecoders)
        LogFmt(LOG_INFO, "Video: sysmodule %s (0x%04X): 0x%08X", m.name, (unsigned)m.id, (unsigned)sceSysmoduleLoadModule(m.id));
    {
        // What the audio decoder library says when asked directly (AvPlayer's own call fails with 0x807F0000 = API_FAIL): each codec
        // type initialised and terminated at once, so the player finds the library as it was.
        int ad = (int)sceKernelLoadStartModule("/system/common/lib/libSceAudiodec.sprx", 0, 0, 0, 0, 0);
        void *initFn = nullptr, *termFn = nullptr;
        if (ad >= 0 && sceKernelDlsym(ad, "sceAudiodecInitLibrary", &initFn) == 0 && sceKernelDlsym(ad, "sceAudiodecTermLibrary", &termFn) == 0)
            for (uint32_t type = 1; type <= 4; type++)
            {
                int rc = ((int (*)(uint32_t))initFn)(type);
                int rt = rc == 0 ? ((int (*)(uint32_t))termFn)(type) : 0;
                LogFmt(LOG_INFO, "Video: sceAudiodecInitLibrary(%u) -> 0x%08X%s", type, (unsigned)rc, rc == 0 ? (rt == 0 ? ", terminated" : ", term failed") : "");
            }
        else
            LogFmt(LOG_WARN, "Video: libSceAudiodec.sprx 0x%08X: functions not found", (unsigned)ad);
    }
    int sys = sceSysmoduleLoadModule(ORBIS_SYSMODULE_AV_PLAYER);
    int handle = (int)sceKernelLoadStartModule("/system/common/lib/libSceAvPlayer.sprx", 0, 0, 0, 0, 0);
    auto sym = [&](const char *name) -> void * {
        void *addr = nullptr;
        if (handle < 0 || sceKernelDlsym(handle, name, &addr) != 0)
            addr = nullptr;
        if (!addr)
            LogFmt(LOG_WARN, "Video: %s missing", name);
        return addr;
    };
    av.init = (FnInit)sym("sceAvPlayerInit");
    av.initEx = (FnInitEx)sym("sceAvPlayerInitEx");
    av.addSource = (FnAddSource)sym("sceAvPlayerAddSource");
    av.getVideoEx = (FnGetVideoEx)sym("sceAvPlayerGetVideoDataEx");
    av.getAudio = (FnGetAudio)sym("sceAvPlayerGetAudioData");
    av.start = (FnHandle)sym("sceAvPlayerStart");
    av.stop = (FnHandle)sym("sceAvPlayerStop");
    av.pause = (FnHandle)sym("sceAvPlayerPause");
    av.resume = (FnHandle)sym("sceAvPlayerResume");
    av.close = (FnHandle)sym("sceAvPlayerClose");
    av.isActive = (FnIsActive)sym("sceAvPlayerIsActive");
    av.currentTime = (FnCurrentTime)sym("sceAvPlayerCurrentTime");
    av.jump = (FnJump)sym("sceAvPlayerJumpToTime");
    av.streamCount = (FnStreamCount)sym("sceAvPlayerStreamCount");
    av.getStreamInfo = (FnGetStreamInfo)sym("sceAvPlayerGetStreamInfo");
    av.enableStream = (FnEnableStream)sym("sceAvPlayerEnableStream");
    av.setSync = (FnSetSync)sym("sceAvPlayerSetAvSyncMode");
    av.postInit = (FnPostInit)sym("sceAvPlayerPostInit");
    av.ok = av.init && av.addSource && av.getVideoEx && av.getAudio && av.start && av.stop && av.pause && av.resume && av.close &&
            av.isActive && av.currentTime && av.jump;
    LogFmt(av.ok ? LOG_INFO : LOG_ERROR, "Video: sysmodule AvPlayer 0x%08X, libSceAvPlayer.sprx 0x%08X: %s", (unsigned)sys,
           (unsigned)handle, av.ok ? "ready" : "unusable");
    return av.ok;
}

// ---- events from AvPlayer's threads ----
// The callbacks below run on threads AvPlayer made, with stacks of its own choosing: they only copy memory, take small locks and
// call Note(); nothing in them formats text or writes a file. Note() puts a record in a lock-free ring that our own threads
// (DrainEvents, called by the fetch thread every few ms) turn into log lines.
enum EvKind
{
    EV_OPEN = 1,
    EV_CLOSE,
    EV_SIZE,       // a = size returned
    EV_READ,       // a = position, b = length
    EV_READ_DONE,  // a = position, b = length, c = result
    EV_HEAP,       // a = size, b = alignment, c = result pointer
    EV_TEXTURE,    // a = size, b = alignment, c = result pointer
    EV_TEXTURE_FREE,
    EV_TEXTURE_FAIL, // a = size, b = result code
    EV_PLAYER_EVENT, // a = id, b = source, c = data pointer
    EV_PLAYER_WARNING,
    EV_WAIT_GAVE_UP, // a = block
};

struct EvSlot
{
    std::atomic<uint64_t> seq;
    uint32_t kind;
    uintptr_t tid;
    uint64_t a, b, c;
    uintptr_t sp;
};
const int kEvRing = 512;
EvSlot s_ring[kEvRing];
std::atomic<uint64_t> s_evHead(0);
uint64_t s_evTail = 0; // under s_evDrainLock
std::mutex s_evDrainLock;
std::set<uintptr_t> s_seenThreads; // under s_evDrainLock
int s_drainReads = 0;               // under s_evDrainLock; reset at each open

void PutEvent(uint32_t kind, uintptr_t tid, uint64_t a, uint64_t b, uint64_t c, uintptr_t sp)
{
    uint64_t i = s_evHead.fetch_add(1);
    EvSlot &e = s_ring[i % kEvRing];
    e.seq.store(0, std::memory_order_release);
    e.kind = kind;
    e.tid = tid;
    e.a = a;
    e.b = b;
    e.c = c;
    e.sp = sp;
    e.seq.store(i + 1, std::memory_order_release);
}

void Note(uint32_t kind, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0)
{
    PutEvent(kind, (uintptr_t)pthread_self(), a, b, c, (uintptr_t)__builtin_frame_address(0));
}

extern "C" int pthread_attr_get_np(pthread_t, pthread_attr_t *); // libkernel; the header has it under _GNU_SOURCE only

// Where a callback thread's stack is (asked from our own thread: pthread_attr_get_np takes any thread).
void LogCallbackThread(uintptr_t tid, uintptr_t sp)
{
    void *addr = nullptr;
    size_t size = 0;
    pthread_attr_t attr;
    int rc = -1;
    if (pthread_attr_init(&attr) == 0)
    {
        rc = pthread_attr_get_np((pthread_t)tid, &attr);
        if (rc == 0)
            pthread_attr_getstack(&attr, &addr, &size);
        pthread_attr_destroy(&attr);
    }
    LogFmt(LOG_INFO, "Video: callback thread %p (%s): stack %p + %llu KB (rc %d), sp %p", (void *)tid, ThreadNameOf(tid), addr,
           (unsigned long long)(size / 1024), rc, (void *)sp);
}

void DrainEvents()
{
    std::unique_lock<std::mutex> lock(s_evDrainLock, std::try_to_lock);
    if (!lock.owns_lock())
        return;
    uint64_t head = s_evHead.load();
    if (head - s_evTail > (uint64_t)kEvRing)
    {
        LogFmt(LOG_WARN, "Video: %llu callback records lost", (unsigned long long)(head - s_evTail - kEvRing));
        s_evTail = head - kEvRing;
    }
    while (s_evTail < head)
    {
        EvSlot &e = s_ring[s_evTail % kEvRing];
        if (e.seq.load(std::memory_order_acquire) != s_evTail + 1)
            break; // still being written
        EvSlot c;
        c.kind = e.kind;
        c.tid = e.tid;
        c.a = e.a;
        c.b = e.b;
        c.c = e.c;
        c.sp = e.sp;
        if (e.seq.load(std::memory_order_acquire) != s_evTail + 1)
            break;
        s_evTail++;
        if (s_seenThreads.insert(c.tid).second)
            LogCallbackThread(c.tid, c.sp);
        const char *who = ThreadNameOf(c.tid);
        bool many = (c.kind == EV_READ || c.kind == EV_READ_DONE) && !(c.kind == EV_READ_DONE && c.c != c.b);
        if (many && ++s_drainReads > 24 && s_drainReads % 64 != 0)
            continue; // the first reads, then one in 64 (always the ones that didn't return what was asked)
        switch (c.kind)
        {
        case EV_OPEN: LogFmt(LOG_INFO, "Video: [cb] file open on %p (%s), sp %p", (void *)c.tid, who, (void *)c.sp); break;
        case EV_CLOSE: LogFmt(LOG_INFO, "Video: [cb] file close on %p, sp %p", (void *)c.tid, (void *)c.sp); break;
        case EV_SIZE:
            LogFmt(LOG_INFO, "Video: [cb] file size %llu on %p (%s), sp %p", (unsigned long long)c.a, (void *)c.tid, who, (void *)c.sp);
            break;
        case EV_READ:
            LogFmt(LOG_INFO, "Video: [cb] read %llu bytes at %llu on %p, sp %p", (unsigned long long)c.b, (unsigned long long)c.a,
                   (void *)c.tid, (void *)c.sp);
            break;
        case EV_READ_DONE:
            LogFmt(LOG_INFO, "Video: [cb] read %llu bytes at %llu -> %lld", (unsigned long long)c.b, (unsigned long long)c.a,
                   (long long)c.c);
            break;
        case EV_HEAP:
            LogFmt(c.c ? LOG_INFO : LOG_ERROR, "Video: [cb] %s block %llu bytes (align %llu): %p on %p (%s), sp %p",
                   (c.b >> 32) ? "direct heap" : "heap", (unsigned long long)c.a, (unsigned long long)(c.b & 0xFFFFFFFFull),
                   (void *)(uintptr_t)c.c, (void *)c.tid, who, (void *)c.sp);
            break;
        case EV_TEXTURE:
            LogFmt(LOG_INFO, "Video: [cb] texture block %llu bytes (align %llu): %p on %p (%s)", (unsigned long long)c.a,
                   (unsigned long long)c.b, (void *)(uintptr_t)c.c, (void *)c.tid, who);
            break;
        case EV_TEXTURE_FREE: LogFmt(LOG_INFO, "Video: [cb] texture block freed: %p", (void *)(uintptr_t)c.a); break;
        case EV_TEXTURE_FAIL:
            LogFmt(LOG_ERROR, "Video: [cb] texture block %llu bytes (align %llu) refused: the frame arena is full", (unsigned long long)c.a,
                   (unsigned long long)c.b);
            break;
        case EV_PLAYER_EVENT:
            LogFmt(LOG_INFO, "Video: [cb] event 0x%llX (source %lld, data %p) on %p (%s)", (unsigned long long)c.a, (long long)c.b,
                   (void *)(uintptr_t)c.c, (void *)c.tid, who);
            break;
        case EV_PLAYER_WARNING: LogFmt(LOG_WARN, "Video: [cb] player warning 0x%08X", (unsigned)c.a); break;
        case EV_WAIT_GAVE_UP: LogFmt(LOG_WARN, "Video: [cb] block %llu not available: the read fails", (unsigned long long)c.a); break;
        }
    }
}

// ---- memory for the player ----
// AvPlayer's decoder thread calls the allocator callbacks while it holds a kernel non-sleeping lock: a syscall there (musl's
// memalign mmap, a contended mutex, sceKernelMapDirectMemory) gets the thread killed with SIGSYS ("copyin: SceAvPlayerVideoDec has
// nonsleeping lock", klog). So the callbacks work on two arenas reserved from direct memory before the player starts: a heap arena
// (the decoder's buffers) and a frame arena (the "texture" memory), each a first-fit allocator behind a spin flag: no syscalls, no
// malloc, no mutex, no logging (Note() is lock-free). A request that doesn't fit returns NULL and is counted.
typedef int (*AllocDirectFn)(off_t, off_t, size_t, size_t, int, off_t *);
typedef int (*MapDirectFn)(void **, size_t, int, int, off_t, size_t);

// An Arena over direct memory reserved by the open thread (WB_ONION, CPU + GPU read/write, 2 MB aligned).
struct DirectArena : Arena
{
    const char *name = "";
    off_t phys = 0;
    int memType = 0;

    // type: 0 WB_ONION (CPU cached), 3 WC_GARLIC, 10 WB_GARLIC. A type the kernel refuses falls back to WB_ONION (logged).
    bool Reserve(const char *n, size_t bytes, int type)
    {
        name = n;
        const size_t kAlign = 2 * 1024 * 1024;
        size_t size = (bytes + kAlign - 1) & ~(kAlign - 1);
        for (int attempt = 0; attempt < 2; attempt++)
        {
            int t = attempt == 0 ? type : 0;
            if (attempt == 1 && type == 0)
                break;
            int rc = ((AllocDirectFn)(void *)sceKernelAllocateDirectMemory)(0, (off_t)sceKernelGetDirectMemorySize(), size, kAlign, t, &phys);
            int rcAlloc = rc;
            void *addr = nullptr;
            if (rc == 0)
                rc = ((MapDirectFn)(void *)sceKernelMapDirectMemory)(&addr, size, 0x33, 0, phys, kAlign);
            if (rc == 0)
            {
                Init((uint8_t *)addr, size);
                memType = t;
                LogFmt(LOG_INFO, "Video: arena %s: %zu MB of direct memory type %d (%s) at %p", name, size >> 20, t,
                       t == 0 ? "WB_ONION" : t == 3 ? "WC_GARLIC" : t == 10 ? "WB_GARLIC" : "?", addr);
                return true;
            }
            if (rcAlloc == 0 && phys)
                sceKernelReleaseDirectMemory(phys, size);
            phys = 0;
            LogFmt(LOG_ERROR, "Video: arena %s: %zu MB of type %d refused: %s 0x%08X", name, size >> 20, t, rcAlloc ? "allocation" : "mapping",
                   (unsigned)rc);
        }
        return false;
    }

    void Release()
    {
        if (!Base())
            return;
        LogFmt(LOG_INFO, "Video: arena %s: peak %zu KB, %u allocations, %u refused, %zu KB still in use", name, Peak() / 1024, Allocs(),
               Failures(), Used() / 1024);
        sceKernelMunmap(Base(), Size());
        sceKernelReleaseDirectMemory(phys, Size());
        Reset();
    }
};
DirectArena s_heapArena, s_dpbArena, s_frameArena;

void *AvAlloc(void *, uint32_t align, uint32_t size)
{
    void *p = s_heapArena.Alloc(align, size);
    if (!p || size >= 256 * 1024)
        Note(EV_HEAP, size, align, (uint64_t)(uintptr_t)p);
    return p;
}

void AvFree(void *, void *mem)
{
    s_heapArena.Free(mem);
}

// The decoder asks for two "texture" blocks: its DPB / work memory (~105 MB at 1080p, 2 MB aligned; Sony's Videodec2 wants it in WC_GARLIC) and the
// output frames (6 x 3.5 MB at 1080p, 256 aligned, any type; WB_ONION so the CPU copies them out quickly). Routed by alignment; a block that
// doesn't fit its own arena tries the other.
void *AvAllocTexture(void *, uint32_t align, uint32_t size)
{
    bool dpb = align >= 0x200000;
    void *p = (dpb ? s_dpbArena : s_frameArena).Alloc(align, size);
    if (!p)
        p = (dpb ? s_frameArena : s_dpbArena).Alloc(align, size);
    Note(p ? EV_TEXTURE : EV_TEXTURE_FAIL, size, align, (uint64_t)(uintptr_t)p);
    return p;
}

void AvFreeTexture(void *, void *mem)
{
    if (s_dpbArena.Contains(mem, 1))
        s_dpbArena.Free(mem);
    else
        s_frameArena.Free(mem);
    Note(EV_TEXTURE_FREE, (uint64_t)(uintptr_t)mem);
}

// True when [p, p + bytes) lies inside memory the decoder was given.
bool InDecoderMemory(const void *p, size_t bytes)
{
    return s_frameArena.Contains(p, bytes) || s_dpbArena.Contains(p, bytes) || s_heapArena.Contains(p, bytes);
}

// Set by VideoZeroCopyProbe: the GPU reads the decoder's frames in place (they are in WC_GARLIC memory and never copied by the CPU).
bool s_zeroCopy = false;
bool s_closeStuck = false; // a player didn't stop (VideoClose): its memory stays, no new player this session

// Both arenas for a video of this size (0 = unknown: sized for 1080p). Observed needs: 864x480 ~26 MB heap + 42 MB frames;
// 1920x1080 ~45 MB heap + 123 MB frames.
bool ReserveArenas(int width, int height)
{
    bool big = width <= 0 || height <= 0 || (int64_t)width * height > 1280 * 720;
    // Observed needs: 864x480 ~26 MB heap + 42 MB frames; 1920x1080 ~45 MB heap + ~105 MB DPB + 20.9 MB output frames (6 frames).
    size_t heapMb = big ? 80 : 48, dpbMb = big ? 128 : 56, frameMb = big ? 48 : 24;
    if (s_own)
        heapMb = dpbMb = 2, frameMb = 84; // the own player takes its decoder memory itself; its 20 output frames (~65 MB) come from the frames arena
    // download_options.txt: avplayer_dpb = type of the decoder's DPB memory (default 0 WB_ONION: on the console the decoder ran at ~13 fps with the DPB
    // in WC_GARLIC and frames in ONION, ~40 fps with everything in ONION), avplayer_mem = type of the output frames (default 0 WB_ONION: the CPU
    // copies them out fast; the zero-copy test makes it 1), avplayer_heap = type of the decoder's heap (default 0). Types: 0 WB_ONION, 1 WC_GARLIC,
    // 2 WB_GARLIC (the kernel's types 0, 3, 10; WB_GARLIC is refused with 0x8002000D). A refused type falls back to WB_ONION (logged).
    static const int kTypes[3] = {0, 3, 10};
    std::string optMem = DownloadOptionString("avplayer_mem"), optHeap = DownloadOptionString("avplayer_heap"),
                optDpb = DownloadOptionString("avplayer_dpb");
    // avplayer_zerocopy=1 decides: the output frames then are WC_GARLIC whatever avplayer_mem says (in b0d45dab a leftover avplayer_mem=0 made the
    // probe skip silently).
    int mem = s_zeroCopy ? 1 : optMem.empty() ? 0 : atoi(optMem.c_str()), heap = optHeap.empty() ? 0 : atoi(optHeap.c_str());
    int dpb = optDpb.empty() ? 0 : atoi(optDpb.c_str());
    if (mem < 0 || mem > 2)
        mem = 0;
    if (heap < 0 || heap > 2)
        heap = 0;
    if (dpb < 0 || dpb > 2)
        dpb = 0;
    LogFmt(LOG_INFO, "Video: memory types: heap %d, DPB %d, output frames %d%s (avplayer_heap / avplayer_dpb / avplayer_mem)", heap, dpb, mem,
           s_zeroCopy ? " (zero-copy)" : "");
    bool ok = s_heapArena.Reserve("heap", heapMb << 20, kTypes[heap]) && s_dpbArena.Reserve("dpb", dpbMb << 20, kTypes[dpb]) &&
              s_frameArena.Reserve("frames", frameMb << 20, kTypes[mem]);
    if (ok && s_zeroCopy && s_frameArena.memType != 3)
    {
        LogFmt(LOG_WARN, "Video: the frames memory isn't WC_GARLIC: no zero-copy, the CPU copies the frames");
        s_zeroCopy = false;
    }
    return ok;
}

void ReleaseArenas()
{
    s_heapArena.Release();
    s_dpbArena.Release();
    s_frameArena.Release();
}

// ---- the file ----
// Network work runs on our own threads (curl + PolarSSL need a big stack; AvPlayer's own threads have 16 KB). Stream mode (default):
// four workers fetch 1 MB ranges ahead of the read position into a temporary file, and AvPlayer reads it through minimal file
// callbacks that only wait for a block to be there. File mode (avplayer_src=file): the whole MP4 is downloaded first and AvPlayer
// opens the path itself. The temporary file is deleted when the player closes.
const uint64_t kBlock = 1024 * 1024;
uint64_t kAheadBlocks = 24;        // how far past the read position the workers go (avplayer_ahead)
const int kMaxWorkers = 8;
int kWorkers = 4;                  // fetch workers (avplayer_workers)
const int kWaitTimeoutMs = 60000;
const char *const kTempDir = "/user/data/FPKGi/tmp";
const char *const kTempFile = "/user/data/FPKGi/tmp/trailer.mp4";
const char *const kAvMarker = "/user/data/FPKGi/video_av_start.txt";
enum
{
    BLK_NONE = 0,
    BLK_BUSY,
    BLK_DONE,
    BLK_FAILED,
};
struct Reader
{
    std::string url;
    uint64_t size = 0;
    std::mutex lock;
    std::vector<uint8_t> state;            // per block (stream mode)
    std::set<uint64_t> needed;             // blocks a callback is waiting for
    std::atomic<int64_t> cursor{0};        // block of the last read
    std::atomic<bool> cancel{false};
    std::atomic<uint64_t> fetched{0}, requests{0};
    uint64_t waits = 0, waitMs = 0;
    // The last second, for the "Video thread" line (reset by it): reads served, bytes, waits for a block and how long.
    std::atomic<uint32_t> statReads{0}, statReadBytes{0}, statWaits{0}, statWaitMsSum{0}, statWaitMsMax{0};
    int fd = -1;                           // stream mode: the temporary file being filled
    std::atomic<int64_t> waitingSince{0};  // ms of the oldest waiting callback, 0 = none
    std::atomic<int> waiters{0};
} s_reader;

std::atomic<bool> s_running(false);
std::atomic<int> s_loadPercent(-1);
bool s_streamMode = true;
static SandboxCred s_curCred;
static bool s_credLowered = false;
std::atomic<bool> s_engineRunning(false); // the download engine is fetching the trailer (progress in its globals)

// One Range request of the trailer's URL (its own HTTPS connection); true on 206 (or 200 for the first bytes).
bool FetchRange(uint64_t from, uint64_t to, std::string &out, std::string *headers = nullptr)
{
    if (s_reader.size && to >= s_reader.size)
        to = s_reader.size - 1;
    HttpOptions o;
    o.timeoutSec = 30;
    o.maxBytes = (size_t)(to - from + 1) + 4096;
    o.ownSlot = true;
    o.cancel = &s_reader.cancel;
    o.headersOut = headers;
    o.headers.push_back("Range: bytes=" + std::to_string((unsigned long long)from) + "-" + std::to_string((unsigned long long)to));
    long code = 0;
    int64_t t0 = NowMs();
    bool ok = HttpFetch(s_reader.url, out, o, &code);
    uint64_t n = ++s_reader.requests;
    if (ok)
        s_reader.fetched += out.size();
    if (n <= 3 || (!ok && !s_reader.cancel))
        LogFmt(ok ? LOG_INFO : LOG_WARN, "Video: range %llu-%llu: HTTP %ld, %zu bytes, %lld ms", (unsigned long long)from,
               (unsigned long long)to, code, out.size(), (long long)(NowMs() - t0));
    return ok && (code == 206 || (code == 200 && from == 0));
}

bool FetchBlockRetry(uint64_t index, std::string &out)
{
    for (int attempt = 0; attempt < 3 && s_running && !s_reader.cancel; attempt++)
    {
        if (attempt)
            SleepMs(300 * attempt);
        if (FetchRange(index * kBlock, index * kBlock + kBlock - 1, out))
            return true;
    }
    return false;
}

uint64_t BlockBytes(uint64_t index)
{
    uint64_t from = index * kBlock;
    return from >= s_reader.size ? 0 : std::min<uint64_t>(kBlock, s_reader.size - from);
}

bool WriteAll(int fd, const std::string &data, uint64_t at)
{
    size_t done = 0;
    while (done < data.size())
    {
        ssize_t n = pwrite(fd, data.data() + done, data.size() - done, (off_t)(at + done));
        if (n <= 0)
            return false;
        done += (size_t)n;
    }
    return true;
}

// The next block to fetch (under the lock): one a callback waits for, else the first missing one past the read position.
int64_t PickBlock()
{
    for (uint64_t n : s_reader.needed)
        if (s_reader.state[n] == BLK_NONE)
            return (int64_t)n;
    uint64_t from = (uint64_t)s_reader.cursor.load(), end = std::min<uint64_t>(from + kAheadBlocks, s_reader.state.size());
    for (uint64_t b = from; b < end; b++)
        if (s_reader.state[b] == BLK_NONE)
            return (int64_t)b;
    return -1;
}

void StreamWorker()
{
    // Above the player's threads (700), like the UI thread (600): its threads must not out-run the network.
    scePthreadSetprio(scePthreadSelf(), 600);
    while (s_running && !s_reader.cancel)
    {
        int64_t b = -1;
        {
            std::lock_guard<std::mutex> lock(s_reader.lock);
            b = PickBlock();
            if (b >= 0)
                s_reader.state[(size_t)b] = BLK_BUSY;
        }
        if (b < 0)
        {
            SleepMs(5);
            continue;
        }
        std::string data;
        bool ok = FetchBlockRetry((uint64_t)b, data) && data.size() == BlockBytes((uint64_t)b) && WriteAll(s_reader.fd, data, (uint64_t)b * kBlock);
        std::lock_guard<std::mutex> lock(s_reader.lock);
        s_reader.state[(size_t)b] = ok ? BLK_DONE : BLK_FAILED;
    }
}

// Waits for one block (called from AvPlayer's thread: small stack, nothing is formatted here).
bool WaitBlock(uint64_t b)
{
    int64_t t0 = 0;
    bool ok = false;
    for (;;)
    {
        bool failed = false;
        {
            std::lock_guard<std::mutex> lock(s_reader.lock);
            uint8_t st = s_reader.state[(size_t)b];
            ok = st == BLK_DONE;
            failed = st == BLK_FAILED;
            if (!ok && !failed)
                s_reader.needed.insert(b);
        }
        if (failed && !s_reader.cancel && s_running)
        {
            // A block whose fetch failed (3 attempts) is fetched again, up to 8 more times with a growing pause (~30 s in all), instead of
            // failing every read of it for the rest of the trailer (a transient DNS error stopped the own player at sample 362).
            static std::vector<uint8_t> s_refetches;
            static std::string s_refetchUrl;
            int n;
            {
                std::lock_guard<std::mutex> lock(s_reader.lock);
                if (s_refetchUrl != s_reader.url)
                    s_refetches.clear(), s_refetchUrl = s_reader.url;
                if (s_refetches.size() < s_reader.state.size())
                    s_refetches.resize(s_reader.state.size(), 0);
                n = s_refetches[(size_t)b]++;
                if (n < 8)
                    s_reader.state[(size_t)b] = BLK_NONE;
            }
            if (n < 8)
            {
                LogFmt(LOG_WARN, "Video: block %llu failed: fetching it again in %d ms (retry %d of 8)", (unsigned long long)b, 500 * (n + 1), n + 1);
                SleepMs(500 * (n + 1));
                continue;
            }
        }
        if (ok || failed || s_reader.cancel || !s_running)
            break;
        if (!t0)
        {
            t0 = NowMs();
            if (s_reader.waiters++ == 0)
                s_reader.waitingSince = t0;
        }
        if (NowMs() - t0 > kWaitTimeoutMs)
        {
            Note(EV_WAIT_GAVE_UP, b);
            break;
        }
        SleepMs(2);
    }
    if (t0)
    {
        if (--s_reader.waiters == 0)
            s_reader.waitingSince = 0;
        std::lock_guard<std::mutex> lock(s_reader.lock);
        s_reader.needed.erase(b);
        s_reader.waits++;
        uint32_t ms = (uint32_t)(NowMs() - t0);
        s_reader.waitMs += ms;
        s_reader.statWaits++;
        s_reader.statWaitMsSum += ms;
        uint32_t cur = s_reader.statWaitMsMax.load();
        while (ms > cur && !s_reader.statWaitMsMax.compare_exchange_weak(cur, ms))
        {
        }
    }
    return ok;
}

int ReadAt(uint8_t *buf, uint64_t pos, uint32_t len)
{
    if (pos >= s_reader.size)
        return 0;
    if (pos + len > s_reader.size)
        len = (uint32_t)(s_reader.size - pos);
    if (len == 0)
        return 0;
    uint64_t first = pos / kBlock, last = (pos + len - 1) / kBlock;
    s_reader.cursor = (int64_t)first;
    for (uint64_t b = first; b <= last; b++)
        if (!WaitBlock(b))
            return -1;
    uint32_t done = 0;
    while (done < len)
    {
        ssize_t n = pread(s_reader.fd, buf + done, len - done, (off_t)(pos + done));
        if (n <= 0)
            break;
        done += (uint32_t)n;
    }
    return done ? (int)done : -1;
}

int FileOpen(void *, const char *)
{
    Note(EV_OPEN);
    return 0;
}
int FileClose(void *)
{
    Note(EV_CLOSE);
    return 0;
}
int FileRead(void *, uint8_t *buf, uint64_t pos, uint32_t len)
{
    s_reader.statReads++;
    s_reader.statReadBytes += len;
    Note(EV_READ, pos, len);
    int n = ReadAt(buf, pos, len);
    Note(EV_READ_DONE, pos, len, (uint64_t)(int64_t)n);
    return n;
}
uint64_t FileSizeCb(void *)
{
    Note(EV_SIZE, s_reader.size);
    return s_reader.size;
}

// Stream mode, for the player's "Buffering..." line: true while a read has been waiting for data for a moment.
bool ReaderBuffering(int *percent)
{
    int64_t since = s_reader.waitingSince.load();
    if (since == 0 || NowMs() - since < 300)
        return false;
    if (percent)
    {
        std::lock_guard<std::mutex> lock(s_reader.lock);
        uint64_t from = (uint64_t)s_reader.cursor.load(), end = std::min<uint64_t>(from + kAheadBlocks, s_reader.state.size()), have = 0;
        for (uint64_t b = from; b < end; b++)
            have += s_reader.state[b] == BLK_DONE;
        *percent = end > from ? (int)(have * 100 / (end - from)) : 100;
    }
    return true;
}

// ---- file mode: download first, play after ----
void RemovePartial(const std::string &path)
{
    unlink((path + ".resume").c_str());
    unlink((path + ".part").c_str());
}

// Several connections, 2 MB ranges each written where it belongs: used when a PKG download is running (the download engine
// keeps its state in globals, so it can only serve one download at a time).
bool ParallelToFile(const std::string &path)
{
    const uint64_t chunk = 2 * 1024 * 1024;
    const int threads = 6;
    std::string part = path + ".part";
    int fd = open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
    {
        SetError("can't write the trailer file");
        return false;
    }
    uint64_t chunks = (s_reader.size + chunk - 1) / chunk;
    std::atomic<uint64_t> next(0), done(0);
    std::atomic<bool> fail(false);
    ThreadHandle handles[threads];
    static const char *const names[threads] = {"video part 1", "video part 2", "video part 3", "video part 4", "video part 5", "video part 6"};
    int started = 0;
    for (int t = 0; t < threads; t++)
    {
        bool ok = StartJoinableThread(handles[t], names[t], [&]() {
            while (!fail && !s_reader.cancel)
            {
                uint64_t i = next++;
                if (i >= chunks)
                    break;
                uint64_t from = i * chunk, to = std::min<uint64_t>(from + chunk, s_reader.size) - 1;
                std::string data;
                bool got = false;
                for (int attempt = 0; attempt < 3 && !got && !s_reader.cancel; attempt++)
                {
                    if (attempt)
                        SleepMs(300 * attempt);
                    got = FetchRange(from, to, data) && data.size() == to - from + 1;
                }
                if (!got || pwrite(fd, data.data(), data.size(), (off_t)from) != (ssize_t)data.size())
                {
                    fail = true;
                    break;
                }
                done += data.size();
                s_loadPercent = (int)(done * 100 / s_reader.size);
            }
        });
        if (ok)
            started++;
    }
    for (int t = 0; t < threads; t++)
        JoinThread(handles[t]);
    close(fd);
    bool ok = started > 0 && !fail && !s_reader.cancel && done == s_reader.size;
    if (ok && rename(part.c_str(), path.c_str()) != 0)
        ok = false;
    if (!ok)
        unlink(part.c_str());
    return ok;
}

// The MP4 into path: the download engine of the PKGs when nothing else uses it, else ParallelToFile.
bool FetchToFile(const std::string &path)
{
    MkdirP(kTempDir);
    int64_t t0 = NowMs();
    bool ok = false, engine = !TasksBusy();
    if (engine)
    {
        LogFmt(LOG_INFO, "Video: downloading with the download engine (parallel ranges)");
        cancelDownload = false; // a stale cancel of an earlier task would stop it at once; nothing else runs now
        s_engineRunning = true;
        ok = BeginDownload(s_reader.url.c_str(), path.c_str());
        s_engineRunning = false;
        if (s_reader.cancel)
            cancelDownload = false;
        if (!ok && !s_reader.cancel)
            LogFmt(LOG_WARN, "Video: the download engine failed (HTTP %ld): trying plain ranges", downloadLastHttpError.load());
    }
    else
        LogFmt(LOG_INFO, "Video: a download is running: fetching with %d plain range connections", 6);
    if (!ok && !s_reader.cancel)
    {
        RemovePartial(path);
        ok = ParallelToFile(path);
    }
    int64_t ms = NowMs() - t0;
    if (ok && FileSize(path) == (int64_t)s_reader.size)
    {
        LogFmt(LOG_INFO, "Video: file mode: %llu bytes in %lld ms (%.1f MB/s) -> %s", (unsigned long long)s_reader.size, (long long)ms,
               ms > 0 ? s_reader.size / 1048576.0 / (ms / 1000.0) : 0.0, path.c_str());
        return true;
    }
    RemovePartial(path);
    unlink(path.c_str());
    if (s_state != VIDEO_ERROR && !s_reader.cancel)
        SetError("can't download the video");
    return false;
}



// ---- playback ----
std::atomic<void *> s_player(nullptr); // set by the open thread, read by the UI and audio threads
std::mutex s_playerLock;               // the UI's calls into the player vs the open thread ending a failed attempt
ThreadHandle s_openThread, s_audioThread, s_eventThread, s_frameThread, s_workers[kMaxWorkers];
// Frames from the "video frames" thread (which polls the player) to the UI: a small ring of cached copies (see FrameLoop). The UI picks,
// for the time a frame will be on the display, the newest one whose pts has come (VideoFrameAt), drops the older ones and hands the pick
// back with VideoFrameDone. States: free, filling (the thread), ready, in use (the UI).
const int kRing = 5;
enum
{
    RING_FREE = 0,
    RING_FILLING,
    RING_READY,
    RING_INUSE,
};
struct RingFrame
{
    void *raw = nullptr;
    size_t cap = 0;
    VideoFrame f;
    int64_t pts = 0; // ms
    int state = RING_FREE;
} s_frameRing[kRing];
std::mutex s_ringLock;
std::atomic<uint32_t> s_ringGen(0);          // bumped by a seek: frames of an older generation are dropped
std::atomic<bool> s_decoderEnded(false);     // the player has no more frames (its stop event after playing, or its time at the duration)
std::atomic<int64_t> s_shownPts(0);          // pts of the frame last handed to the UI
std::atomic<bool> s_syncNone(false);         // AV sync off in the player (default): the UI paces the frames by pts
Pacer s_pacer;                               // UI thread: which ready frame goes on which vblank (src/pacer.hpp)
int64_t s_endedSince = 0;                    // UI thread
int s_pacingShown = 0, s_pacingRepeats = 0, s_pacingDrops = 0; // UI thread, since VideoPacingStats
bool s_haveShown = false;                    // UI thread: a frame has been shown (repeats make sense)
std::atomic<int> s_emptyPolls(0);
std::atomic<uint64_t> s_copyUs(0), s_copies(0);
inline int64_t NowUs()
{
    return (int64_t)sceKernelGetProcessTime();
}
int s_workersStarted = 0;
std::atomic<bool> s_haveFirstFrame(false);
std::atomic<bool> s_audioFlush(false);
// The own player's audio as it plays (AudioLoop): the pts of the block AudioOut is playing and when that was seen; -1 = none. The video
// follows it (VideoFrameAt -> Pacer::Follow).
std::atomic<int64_t> s_audioClockMs(-1), s_audioClockAt(0);
std::atomic<bool> s_sawReady(false), s_sawPlay(false);
std::atomic<int64_t> s_lastFrameMs(0);
std::atomic<int> s_polls(0), s_frames(0); // GetVideoDataEx calls and the frames they gave, for the state log
std::atomic<int> s_lateDropped(0);         // frames skipped because they were already late
std::string s_filePath;
int s_videoW = 0, s_videoH = 0; // from the catalog, for the arenas
int s_frameRejects = 0;

// AvPlayer's events: 0x01 stopped, 0x02 ready, 0x03 playing, 0x04 paused, 0x05 buffering, 0x20 warning. A "stopped" before the
// player was ever ready or playing is its starting state, not the end.
void OnEvent(void *, int32_t id, int32_t source, void *data)
{
    Note(EV_PLAYER_EVENT, (uint64_t)(uint32_t)id, (uint64_t)(int64_t)source, (uint64_t)(uintptr_t)data);
    if (id == 0x02)
        s_sawReady = true;
    else if (id == 0x03)
    {
        s_sawPlay = true;
        if (s_state == VIDEO_LOADING)
            s_state = VIDEO_PLAYING;
    }
    else if (id == 0x01 && s_sawPlay && s_state != VIDEO_ERROR && s_state != VIDEO_IDLE)
        s_decoderEnded = true; // no more frames; the UI says "ended" once the ring has been shown
    else if (id == 0x20 && data)
        Note(EV_PLAYER_WARNING, (uint32_t) * (int32_t *)data);
}

// The callbacks' records into the log, every few ms.
void EventLoop()
{
    while (s_running)
    {
        DrainEvents();
        SleepMs(3);
    }
    DrainEvents();
}

// Sound: AvPlayer's PCM (s16, any rate / channel count) -> 48 kHz stereo blocks for sceAudioOut. The MAIN port takes
// SCE_USER_SERVICE_USER_ID_SYSTEM (0xFF), not a user's id. Without a port the PCM is still taken and dropped, so the
// player's queues don't stall the picture.
int OpenAudioPort(uint32_t &grain)
{
    int rc = sceAudioOutInit();
    int32_t fg = g_userId >= 0 ? g_userId : 0xFF;
    struct Try
    {
        int32_t user;
        uint32_t grain;
    } tries[] = {{0xFF, 1024}, {fg, 1024}, {0xFF, 256}, {fg, 256}};
    for (const Try &t : tries)
    {
        int port = sceAudioOutOpen(t.user, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, t.grain, 48000, ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
        LogFmt(port >= 0 ? LOG_INFO : LOG_WARN, "Video: sceAudioOutInit 0x%08X, sceAudioOutOpen(user 0x%X, main, grain %u, 48 kHz) -> 0x%08X",
               (unsigned)rc, (unsigned)t.user, t.grain, (unsigned)port);
        if (port >= 0)
        {
            grain = t.grain;
            return port;
        }
    }
    LogFmt(LOG_ERROR, "Video: no audio port: the trailer plays without sound");
    return -1;
}


// Once the player says it is ready: its streams in the log; enable: the first video and audio stream are enabled here (autoStart off).
void LogStreams(void *player, bool enable)
{
    if (!av.streamCount || !av.getStreamInfo)
        return;
    int n = av.streamCount(player);
    LogFmt(LOG_INFO, "Video: %d stream(s)", n);
    int video = -1, audio = -1;
    for (int i = 0; i < n && i < 8; i++)
    {
        AvStreamInfo si;
        memset(&si, 0, sizeof(si));
        int rc = av.getStreamInfo(player, (uint32_t)i, &si);
        if (rc < 0)
        {
            LogFmt(LOG_WARN, "Video: stream %d info: 0x%08X", i, (unsigned)rc);
            continue;
        }
        if (si.type == 0)
            LogFmt(LOG_INFO, "Video: stream %d: video %ux%u, aspect %.3f, duration %llu ms, start %llu", i, si.details.video.width,
                   si.details.video.height, si.details.video.aspect, (unsigned long long)si.duration, (unsigned long long)si.startTime);
        else if (si.type == 1)
            LogFmt(LOG_INFO, "Video: stream %d: audio %u ch, %u Hz, duration %llu ms", i, (unsigned)si.details.audio.channels,
                   si.details.audio.sampleRate, (unsigned long long)si.duration);
        else
            LogFmt(LOG_INFO, "Video: stream %d: type %u", i, si.type);
        if (si.type == 0 && video < 0)
            video = i;
        if (si.type == 1 && audio < 0)
            audio = i;
    }
    if (enable && av.enableStream)
    {
        if (video >= 0)
            LogFmt(LOG_INFO, "Video: enable video stream %d: 0x%08X", video, (unsigned)av.enableStream(player, (uint32_t)video));
        if (audio >= 0)
        {
            // libSceAudiodec(M4AAC) refuses to start while both of these capability bits are set;
            // the sandbox escape sets every bit. Drop just those two for the audio decoder start.
            SandboxCred cur, low;
            bool lowered = SandboxGetCred(cur);
            if (lowered)
            {
                low = cur;
                low.caps0 &= ~((1ULL << 62) | (1ULL << 60));
                lowered = SandboxSetCred(low);
            }
            int rc = av.enableStream(player, (uint32_t)audio);
            if (lowered)
                SandboxSetCred(cur);
            if (s_credLowered)
            {
                SandboxSetCred(s_curCred);
                s_credLowered = false;
            }
            LogFmt(rc < 0 ? LOG_WARN : LOG_INFO, "Video: enable audio stream %d: 0x%08X%s", audio, (unsigned)rc, rc < 0 ? " (video only)" : "");
        }
    }
}

// Sound, plus what is polled around the player: its streams once ready, a Start when nothing played by itself, a log of its state
// for the first seconds, and the end when the time is at the duration and no frame comes.
void AudioLoop()
{
    uint32_t grain = 1024;
    int port = OpenAudioPort(grain);
    const size_t blockSamples = (size_t)grain * 2;
    std::vector<int16_t> ring;   // stereo frames, 48 kHz
    std::vector<int16_t> block(blockSamples);
    double phase = 0;            // resampler position inside the current input frame
    double ringPts = -1, prevBlockPts = -1; // pts (ms) of the ring's first sample, of the block given to AudioOut before the last
    int16_t lastL = 0, lastR = 0;
    bool logged = false, startTried = false, streamsLogged = false, streamsAfterReady = false;
    int64_t readyAt = 0, lastDiag = 0, playerSeenAt = 0;
    int diags = 0;
    while (s_running)
    {
        void *player = s_player.load();
        int64_t now = NowMs();
        if (!player)
        {
            SleepMs(10);
            continue;
        }
        if (!playerSeenAt)
            playerSeenAt = now;
        if (s_sawReady && !readyAt)
        {
            readyAt = now;
            LogFmt(LOG_INFO, "Video: player ready");
        }
        // The streams in the log once ready (or after 1.5 s if no ready event ever comes; again when it does).
        if (!streamsAfterReady && (s_sawReady || (!streamsLogged && now - playerSeenAt > 1500)))
        {
            streamsAfterReady = s_sawReady;
            streamsLogged = true;
            LogStreams(player, false);
        }
        if (readyAt && !startTried && !s_sawPlay && !s_haveFirstFrame && now - readyAt > 800)
        {
            startTried = true;
            LogFmt(LOG_INFO, "Video: nothing played 800 ms after ready: sceAvPlayerStart -> 0x%08X", (unsigned)av.start(player));
        }
        VideoState st = (VideoState)s_state.load();
        if (diags < 25 && now - lastDiag >= 1000 && (st == VIDEO_LOADING || st == VIDEO_PLAYING))
        {
            lastDiag = now;
            diags++;
            LogFmt(LOG_INFO, "Video: state %d, ready %d, play %d, active %d, time %llu ms, %d frame polls, %d frames", (int)st,
                   (int)s_sawReady.load(), (int)s_sawPlay.load(), (int)av.isActive(player), (unsigned long long)av.currentTime(player),
                   s_polls.load(), s_frames.load());
        }
        if (st == VIDEO_PLAYING && s_haveFirstFrame && s_durationMs > 0 && now - s_lastFrameMs.load() > 1500 &&
            (int64_t)av.currentTime(player) >= s_durationMs - 300)
        {
            LogFmt(LOG_INFO, "Video: the time reached the duration and no frame came: the end");
            s_decoderEnded = true;
        }
        if (s_audioFlush.exchange(false))
        {
            ring.clear();
            ringPts = prevBlockPts = -1;
            s_audioClockMs = -1;
        }
        if (st != VIDEO_PLAYING && !(st == VIDEO_LOADING && readyAt))
        {
            ring.clear();
            ringPts = prevBlockPts = -1;
            s_audioClockMs = -1;
            SleepMs(10);
            continue;
        }
        AvFrameInfo fi;
        memset(&fi, 0, sizeof(fi));
        bool got = av.getAudio(player, &fi) && fi.data && fi.details.audio.channels > 0 && fi.details.audio.sampleRate > 0 &&
                   fi.details.audio.size > 0;
        if (got && port >= 0)
        {
            int ch = fi.details.audio.channels, rate = (int)fi.details.audio.sampleRate;
            int frames = (int)(fi.details.audio.size / (2 * ch));
            if (!logged)
            {
                logged = true;
                LogFmt(LOG_INFO, "Video: audio %d ch, %d Hz, %d frames per packet", ch, rate, frames);
            }
            if (ring.empty())
                ringPts = (double)fi.timestamp; // the ring's first sample is this packet's first
            const int16_t *in = (const int16_t *)fi.data;
            double step = (double)rate / 48000.0;
            for (int i = 0; i < frames; i++)
            {
                int16_t l = in[i * ch], r = ch > 1 ? in[i * ch + 1] : l;
                if (rate == 48000)
                {
                    ring.push_back(l);
                    ring.push_back(r);
                    continue;
                }
                // Linear interpolation between the previous input frame and this one.
                while (phase < 1.0)
                {
                    ring.push_back((int16_t)(lastL + (l - lastL) * phase));
                    ring.push_back((int16_t)(lastR + (r - lastR) * phase));
                    phase += step;
                }
                phase -= 1.0;
                lastL = l;
                lastR = r;
            }
        }
        if (port >= 0 && ring.size() >= blockSamples)
        {
            memcpy(block.data(), ring.data(), blockSamples * sizeof(int16_t));
            ring.erase(ring.begin(), ring.begin() + blockSamples);
            double blockPts = ringPts;
            if (ringPts >= 0)
                ringPts += grain * 1000.0 / 48000.0;
            sceAudioOutOutput(port, block.data()); // blocks until the previous block is playing
            // Now the previous block plays: that is the audio clock (the own player's video follows it).
            if (prevBlockPts >= 0)
            {
                s_audioClockMs = (int64_t)prevBlockPts;
                s_audioClockAt = NowMs();
            }
            prevBlockPts = blockPts;
        }
        else if (!got)
            SleepMs(port >= 0 ? 2 : 5);
    }
    if (port >= 0)
    {
        sceAudioOutOutput(port, nullptr); // drain
        sceAudioOutClose(port);
    }
}

// The marker names the mode and this build: a marker left by another build (a crash that is long fixed) is ignored.
const char *const kBuildStamp = __DATE__ " " __TIME__;

void WriteAvMarker(const char *mode)
{
    FILE *m = fopen(kAvMarker, "w");
    if (m)
    {
        fprintf(m, "%s %s", mode, kBuildStamp);
        fclose(m);
    }
}

// "stream" / "file" when the marker was left by this build, "" when absent; *stale tells a marker of another build (deleted).
std::string ReadAvMarker(bool *stale)
{
    *stale = false;
    char buf[96] = {0};
    FILE *m = fopen(kAvMarker, "r");
    if (!m)
        return "";
    size_t n = fread(buf, 1, sizeof(buf) - 1, m);
    fclose(m);
    buf[n] = 0;
    std::string text = buf;
    size_t sp = text.find(' ');
    if (sp == std::string::npos || text.substr(sp + 1) != kBuildStamp)
    {
        *stale = true;
        unlink(kAvMarker);
        return "";
    }
    return text.substr(0, sp);
}

// Learns the size when the catalog has none (the first block's Content-Range: "bytes 0-1048575/41234567"); the block is kept.
bool LearnSize(std::string &firstBlock)
{
    std::string headers;
    if (!FetchRange(0, kBlock - 1, firstBlock, &headers))
        return false;
    s_reader.size = ContentRangeTotal(headers, firstBlock.size());
    return s_reader.size > 0;
}

// Stream mode: the temporary file and the workers that fill it.
bool StartStream(std::string &firstBlock)
{
    MkdirP(kTempDir);
    unlink(kTempFile);
    s_reader.fd = open(kTempFile, O_RDWR | O_CREAT | O_TRUNC, 0666);
    if (s_reader.fd < 0)
    {
        SetError("can't write the temporary file");
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(s_reader.lock);
        s_reader.state.assign((size_t)((s_reader.size + kBlock - 1) / kBlock), BLK_NONE);
        s_reader.needed.clear();
        s_reader.cursor = 0;
        if (!firstBlock.empty() && firstBlock.size() == BlockBytes(0) && WriteAll(s_reader.fd, firstBlock, 0))
            s_reader.state[0] = BLK_DONE;
    }
    static const char *const names[kMaxWorkers] = {"video fetch 1", "video fetch 2", "video fetch 3", "video fetch 4",
                                                   "video fetch 5", "video fetch 6", "video fetch 7", "video fetch 8"};
    // download_options.txt: avplayer_workers (fetch connections, 1..8, default 4), avplayer_ahead (blocks of 1 MB fetched past the
    // read position, 4..200, default 24).
    std::string optWorkers = DownloadOptionString("avplayer_workers"), optAhead = DownloadOptionString("avplayer_ahead");
    kWorkers = optWorkers.empty() ? 4 : std::max(1, std::min(kMaxWorkers, atoi(optWorkers.c_str())));
    kAheadBlocks = optAhead.empty() ? 24 : (uint64_t)std::max(4, std::min(200, atoi(optAhead.c_str())));
    s_workersStarted = 0;
    for (int i = 0; i < kWorkers; i++)
        if (StartJoinableThread(s_workers[i], names[i], StreamWorker))
            s_workersStarted++;
    LogFmt(LOG_INFO, "Video: stream: %zu blocks of 1 MB, %d workers, %llu blocks ahead", s_reader.state.size(), s_workersStarted,
           (unsigned long long)kAheadBlocks);
    return s_workersStarted > 0;
}

// A frame the player gave, checked and turned into a VideoFrame; false when it can't be used. Nothing is read before the numbers make
// sense and the planes lie inside memory the decoder was given. The first one is logged.
bool AcceptFrame(const AvFrameInfoEx &fi, VideoFrame &f)
{
    const AvVideoEx &v = fi.details.video;
    bool first = !s_haveFirstFrame.load();
    if (first)
        LogFmt(LOG_INFO, "Video: first frame data %p, %ux%u pitch %u, crop l%u r%u t%u b%u, %u fps, aspect %.3f, %u/%u bits, full range %d",
               fi.data, v.width, v.height, v.pitch, v.cropLeft, v.cropRight, v.cropTop, v.cropBottom, v.framerate, v.aspect, v.lumaBits,
               v.chromaBits, (int)v.fullRange);
    int pitch = v.pitch ? (int)v.pitch : (int)v.width;
    bool sane = v.width >= 16 && v.width <= 4096 && v.height >= 16 && v.height <= 2304 && pitch >= (int)v.width && pitch <= 8192 &&
                v.cropLeft < v.width && v.cropTop < v.height && ((uintptr_t)fi.data & 15) == 0;
    size_t planes = sane ? (size_t)pitch * v.height * 3 / 2 : 0;
    if (!sane || !InDecoderMemory(fi.data, planes))
    {
        if (s_frameRejects++ < 5)
            LogFmt(LOG_ERROR, "Video: frame rejected (%s): data %p, %ux%u pitch %u, %zu bytes of planes", sane ? "outside the decoder's memory" : "odd size or alignment",
                   fi.data, v.width, v.height, v.pitch, planes);
        if (s_frameRejects >= 5 && s_state != VIDEO_ERROR)
            SetError("the decoder gave a frame that can't be read");
        return false;
    }
    // Crops may count the padding up to the pitch (right) and the aligned height (bottom).
    int w = (int)v.cropRight >= pitch - (int)v.width ? pitch - (int)v.cropLeft - (int)v.cropRight
                                                     : (int)v.width - (int)v.cropLeft - (int)v.cropRight;
    int h = (int)v.height - (int)v.cropTop - (int)v.cropBottom;
    if (w <= 0 || w > pitch)
        w = (int)v.width;
    if (h <= 0 || h > (int)v.height)
        h = (int)v.height;
    if (first)
    {
        s_haveFirstFrame = true;
        unlink(kAvMarker); // the player got as far as a picture: the callbacks work
        LogFmt(LOG_INFO, "Video: first frame accepted: visible %dx%d; %s", w, h, LibcMemoryReport().c_str());
        if (s_state == VIDEO_LOADING)
            s_state = VIDEO_PLAYING;
    }
    f.y = (const uint8_t *)fi.data;
    f.uv = f.y + (size_t)pitch * v.height;
    f.pitch = pitch;
    f.alignedH = (int)v.height;
    f.w = w;
    f.h = h;
    f.bt709 = h >= 720;
    f.fullRange = v.fullRange;
    return true;
}

// Polls the player for frames in a loop (1 ms nap when it has none), copies each out of the decoder's memory into a free ring slot
// (the memory may be write-combined: only streaming loads read it fast) and logs once a second what the player delivers and how fast
// its clock runs against ours. Nothing is polled while the ring is full or before the player is ready.
void FrameLoop()
{
    int64_t statWall = 0, statTime = -1;
    int statPolls = 0, statEmpty = 0, statFrames = 0;
    while (s_running)
    {
        int64_t now = NowMs();
        VideoState st = (VideoState)s_state.load();
        if (statWall == 0 || st != VIDEO_PLAYING)
        {
            statWall = now;
            statTime = -1;
            statPolls = statEmpty = statFrames = 0;
        }
        else if (now - statWall >= 1000)
        {
            void *player = s_player.load();
            int64_t media = player ? (int64_t)av.currentTime(player) : -1;
            double rate = statTime >= 0 && media >= 0 ? (double)(media - statTime) / (double)(now - statWall) : 0.0;
            uint32_t reads = s_reader.statReads.exchange(0), readBytes = s_reader.statReadBytes.exchange(0), waits = s_reader.statWaits.exchange(0),
                     waitSum = s_reader.statWaitMsSum.exchange(0), waitMax = s_reader.statWaitMsMax.exchange(0);
            int ahead = 0, ready = 0;
            if (s_streamMode)
            {
                std::lock_guard<std::mutex> lock(s_reader.lock);
                for (size_t b = (size_t)s_reader.cursor.load(); b < s_reader.state.size() && s_reader.state[b] == BLK_DONE; b++)
                    ahead++;
            }
            {
                std::lock_guard<std::mutex> lock(s_ringLock);
                for (const RingFrame &r : s_frameRing)
                    ready += r.state == RING_READY;
            }
            uint64_t copyUs = s_copyUs.exchange(0), copies = s_copies.exchange(0);
            LogFmt(LOG_INFO, "Video thread: %d polls (%d empty), %d frames/s, copy %.2f ms/frame, %d ready in the ring, decoder clock x%.2f%s; input: %u reads (%u KB), %u waits (max %u ms, avg %u ms), %d blocks buffered ahead",
                   statPolls, statEmpty, statFrames, copies ? copyUs / 1000.0 / copies : 0.0, ready, rate, s_syncNone ? " (AV sync off)" : "", reads,
                   readBytes / 1024, waits, waitMax, waits ? waitSum / waits : 0, ahead);
            statWall = now;
            statTime = media;
            statPolls = statEmpty = statFrames = 0;
        }
        if (statTime < 0)
        {
            void *player = s_player.load();
            statTime = player ? (int64_t)av.currentTime(player) : -1;
        }
        if (st != VIDEO_LOADING && st != VIDEO_PLAYING)
        {
            SleepMs(5);
            continue;
        }
        if (!s_sawReady && !s_sawPlay)
        {
            SleepMs(20); // nothing to take before the player is ready: no polling while it opens and the file is still arriving
            continue;
        }
        int slot = -1;
        {
            std::lock_guard<std::mutex> lock(s_ringLock);
            // Zero-copy: the player's frame stays in its memory until the UI has converted it, and the player recycles it at the next poll: one
            // frame at a time, so nothing is polled while the ring holds anything.
            bool busy = false;
            if (s_zeroCopy)
                for (int i = 0; i < kRing; i++)
                    busy = busy || s_frameRing[i].state != RING_FREE;
            for (int i = 0; i < kRing && slot < 0 && !busy; i++)
                if (s_frameRing[i].state == RING_FREE)
                {
                    s_frameRing[i].state = RING_FILLING;
                    slot = i;
                }
        }
        if (slot < 0)
        {
            SleepMs(1); // the ring is full: the decoder runs ahead of the display by as much as it holds
            continue;
        }
        uint32_t gen = s_ringGen.load();
        AvFrameInfoEx fi;
        memset(&fi, 0, sizeof(fi));
        bool got = false;
        {
            std::lock_guard<std::mutex> lock(s_playerLock);
            void *player = s_player.load();
            if (player)
            {
                s_polls++;
                statPolls++;
                got = av.getVideoEx(player, &fi) && fi.data;
                if (got)
                {
                    s_frames++;
                    statFrames++;
                    // Paced by the player: a frame already well behind its clock isn't worth converting, take the next one.
                    for (int extra = 0; extra < 4 && !s_syncNone; extra++)
                    {
                        if ((int64_t)fi.timestamp + 45 >= (int64_t)av.currentTime(player))
                            break;
                        AvFrameInfoEx next;
                        memset(&next, 0, sizeof(next));
                        if (!av.getVideoEx(player, &next) || !next.data)
                            break;
                        s_frames++;
                        statFrames++;
                        s_lateDropped++;
                        fi = next;
                    }
                }
            }
        }
        VideoFrame f;
        bool ok = got && AcceptFrame(fi, f);
        size_t planes = ok ? (size_t)f.pitch * f.alignedH * 3 / 2 : 0;
        RingFrame &r = s_frameRing[slot];
        if (ok && s_zeroCopy)
        {
            f.zeroCopy = true;
            s_lastFrameMs = NowMs();
        }
        else if (ok && r.cap < planes)
        {
            free(r.raw);
            r.raw = nullptr;
            r.cap = 0;
            if (posix_memalign(&r.raw, 64, planes) != 0)
            {
                r.raw = nullptr;
                LogFmt(LOG_ERROR, "Video: no memory for a %zu KB frame copy", planes / 1024);
                ok = false;
            }
            else
                r.cap = planes;
        }
        if (ok && !s_zeroCopy)
        {
            int64_t c0 = NowUs();
            StreamCopy((uint8_t *)r.raw, f.y, planes);
            s_copyUs += (uint64_t)(NowUs() - c0);
            s_copies++;
            f.y = (const uint8_t *)r.raw;
            f.uv = f.y + (size_t)f.pitch * f.alignedH;
            s_lastFrameMs = NowMs();
        }
        {
            std::lock_guard<std::mutex> lock(s_ringLock);
            if (ok && gen == s_ringGen.load())
            {
                r.f = f;
                r.pts = (int64_t)fi.timestamp;
                r.state = RING_READY;
            }
            else
                r.state = RING_FREE;
        }
        if (!got)
        {
            statEmpty++;
            s_emptyPolls++;
            SleepMs(1);
        }
    }
}

// ---- one player attempt, and the ways to start it ----
// autoStart off; on "ready" we enable the first video stream, the first audio stream when it accepts it (else the trailer is video only:
// with autoStart the player stops when its audio stream can't be enabled) and start. A second attempt with a fresh player if the first
// stopped by itself or stayed silent with no data arriving.

// Ends the player of an attempt (nothing else uses it: the UI polls frames under s_playerLock).
void StopPlayer()
{
    void *p;
    {
        std::lock_guard<std::mutex> lock(s_playerLock);
        p = s_player.exchange(nullptr);
    }
    if (!p)
        return;
    av.stop(p);
    av.close(p);
    DrainEvents();
}

// Init + AddSource with the current memory setup, then wait for a sign of life; false when the player stopped or stayed silent.
bool PlayerAttempt(bool autoStart)
{
    AvInitData init;
    memset(&init, 0, sizeof(init));
    init.memory.allocate = AvAlloc;
    init.memory.deallocate = AvFree;
    init.memory.allocateTexture = AvAllocTexture;
    init.memory.deallocateTexture = AvFreeTexture;
    if (s_streamMode)
    {
        init.file.open = FileOpen;
        init.file.close = FileClose;
        init.file.readOffset = FileRead;
        init.file.size = FileSizeCb;
    }
    init.events.event = OnEvent;
    init.debugLevel = 3; // everything: AvPlayer's own messages reach the klog
    // download_options.txt: avplayer_frames (output frame buffers, default 6), avplayer_prio (the player's thread priority, default
    // 700; 600 made the first range request take 12 s, the player's threads out-ran the fetch workers), avplayer_sync=none (AV sync
    // off from the start, the UI paces).
    std::string optFrames = DownloadOptionString("avplayer_frames"), optPrio = DownloadOptionString("avplayer_prio");
    int frames = optFrames.empty() ? 6 : atoi(optFrames.c_str()), prio = optPrio.empty() ? 700 : atoi(optPrio.c_str());
    init.basePriority = prio >= 256 && prio <= 767 ? prio : 700;
    init.videoFramebuffers = frames >= 2 && frames <= 12 ? frames : 6;
    LogFmt(LOG_INFO, "Video: %d output frame buffers, player thread priority %d", (int)init.videoFramebuffers, (int)init.basePriority);
    init.autoStart = autoStart;
    init.defaultLanguage = "en";
    s_sawReady = s_sawPlay = false;
    s_polls = s_frames = 0;
    LogStep("video: sceAvPlayerInit");
    void *p = nullptr;
    // sceAvPlayerInitEx (avplayer_initex=0: the plain init): the video decoder thread gets its own priority (avplayer_vdec_prio, default 450,
    // above the UI's 600 and the download connections) and affinity (avplayer_vdec_affinity, hex mask, default 0x3F = the 6 cores; e.g. 0x20
    // = core 5 only; the decoder's own threads inherit it). The ~40 fps cap of 1080p60 is the same with both decoders and follows the
    // content: the CPU part of the decoding (CABAC) at priority 700 next to our other threads is the suspect.
    if (av.initEx && DownloadOptionString("avplayer_initex") != "0")
    {
        std::string optVp = DownloadOptionString("avplayer_vdec_prio"), optVa = DownloadOptionString("avplayer_vdec_affinity");
        int vprio = optVp.empty() ? 450 : atoi(optVp.c_str());
        uint32_t vaff = optVa.empty() ? 0x3F : (uint32_t)strtoul(optVa.c_str(), nullptr, 16);
        if (vprio < 256 || vprio > 767)
            vprio = 450;
        if (!vaff || (vaff & ~0x3Fu))
            vaff = 0x3F;
        AvInitDataEx ex;
        memset(&ex, 0, sizeof(ex));
        ex.thisSize = sizeof(ex);
        ex.memory = init.memory;
        ex.file = init.file;
        ex.events = init.events;
        ex.defaultLanguage = init.defaultLanguage;
        ex.debugLevel = init.debugLevel;
        uint32_t base = init.basePriority;
        ex.audioDecoderPriority = (uint32_t)std::min<int>(vprio, (int)base), ex.audioDecoderAffinity = 0x3F;
        ex.videoDecoderPriority = (uint32_t)vprio, ex.videoDecoderAffinity = vaff;
        ex.demuxerPriority = (uint32_t)std::min<int>(vprio + 50, (int)base), ex.demuxerAffinity = 0x3F;
        ex.controllerPriority = base, ex.controllerAffinity = 0x3F;
        ex.httpStreamingPriority = base, ex.httpStreamingAffinity = 0x3F;
        ex.fileStreamingPriority = base, ex.fileStreamingAffinity = 0x3F;
        ex.videoFramebuffers = init.videoFramebuffers;
        ex.autoStart = init.autoStart;
        int rc = av.initEx(&ex, &p);
        LogFmt(LOG_INFO, "Video: sceAvPlayerInitEx (video decoder priority %u, affinity 0x%X; audio %u, demuxer %u, others %u) -> 0x%08X, %p",
               ex.videoDecoderPriority, ex.videoDecoderAffinity, ex.audioDecoderPriority, ex.demuxerPriority, base, (unsigned)rc, p);
        if (rc < 0)
            p = nullptr;
    }
    if (!p)
    {
        p = av.init(&init);
        LogFmt(LOG_INFO, "Video: sceAvPlayerInit -> %p", p);
    }
    DrainEvents();
    if (!p)
        return false;
    s_syncNone = false;
    // AV sync off by default (avplayer_sync=default keeps the player's own pacing): the decoder runs ahead into the ring and the UI shows
    // each frame at the vblank its pts falls on.
    if (DownloadOptionString("avplayer_sync") != "default" && av.setSync)
    {
        int rc = av.setSync(p, 1);
        LogFmt(LOG_INFO, "Video: sceAvPlayerSetAvSyncMode(none) -> 0x%08X", (unsigned)rc);
        s_syncNone = rc >= 0;
    }
    else if (!av.setSync)
        LogFmt(LOG_INFO, "Video: sceAvPlayerSetAvSyncMode isn't exported by this firmware");
    // Decoder experiments (the 1080p60 clip decodes at ~40 fps whatever the memory): sceAvPlayerPostInit, before the source, only when asked.
    // avplayer_demux_kb (demux video buffer, default 256 KB for MP4, 128..16384), avplayer_vdec (0 the platform's decoder, 3 SOFTWARE2 = the
    // compute decoder), avplayer_vdec_depth (SOFTWARE2's pipeline depth 1..8, default 6). SceAvPlayerPostInitData (layout observed on the firmware):
    // demuxVideoBufferSize @0, videoDecoderInit @4 (type @4, avcSw2: affinity @8, priority @12, depth @16, pipe @17, queue @18, interlaced
    // @19), audioDecoderInit @36, httpCtx @68, reserved @76, 132 bytes.
    {
        std::string dk = DownloadOptionString("avplayer_demux_kb"), vt = DownloadOptionString("avplayer_vdec"),
                    vd = DownloadOptionString("avplayer_vdec_depth");
        if (av.postInit && (!dk.empty() || !vt.empty()))
        {
            uint8_t pi[132];
            memset(pi, 0, sizeof(pi));
            uint32_t demux = dk.empty() ? 0 : (uint32_t)atoi(dk.c_str()) * 1024;
            int32_t type = vt.empty() ? 0 : atoi(vt.c_str());
            uint8_t depth = (uint8_t)(vd.empty() ? 0 : atoi(vd.c_str()));
            memcpy(pi, &demux, 4);
            memcpy(pi + 4, &type, 4);
            pi[16] = depth;
            int rc = av.postInit(p, pi);
            LogFmt(LOG_INFO, "Video: sceAvPlayerPostInit(demux video buffer %u KB, video decoder type %d, depth %d) -> 0x%08X", demux / 1024, (int)type,
                   (int)depth, (unsigned)rc);
        }
        else if (!dk.empty() || !vt.empty())
            LogFmt(LOG_INFO, "Video: sceAvPlayerPostInit isn't exported: avplayer_demux_kb / avplayer_vdec ignored");
    }
    LogStep("video: sceAvPlayerAddSource");
    // libSceAudiodec(M4AAC) refuses to start while two capability bits set by the sandbox escape are on;
    // keep them cleared from here until the audio stream is enabled (see LogStreams).
    if (av.enableStream)
    {
        SandboxCred cur;
        if (SandboxGetCred(cur))
        {
            s_curCred = cur;
            SandboxCred low = cur;
            low.caps0 &= ~((1ULL << 62) | (1ULL << 60));
            if (SandboxSetCred(low))
                s_credLowered = true;
        }
    }
    int rc = av.addSource(p, s_streamMode ? "trailer.mp4" : s_filePath.c_str());
    LogFmt(rc >= 0 ? LOG_INFO : LOG_ERROR, "Video: %s 0x%08X", s_own ? "own player AddSource" : "sceAvPlayerAddSource", (unsigned)rc);
    DrainEvents();
    if (rc < 0)
    {
        av.stop(p);
        av.close(p);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(s_playerLock);
        s_player = p;
    }
    int64_t t0 = NowMs(), inactiveSince = 0, lastProgress = t0, lastLog = t0;
    uint64_t lastBytes = s_reader.fetched.load();
    bool manualDone = false;
    while (s_running)
    {
        if (s_frames > 0 || s_sawPlay)
        {
            LogFmt(LOG_INFO, "Video: the player plays after %lld ms (ready %d, play %d, frames %d)", (long long)(NowMs() - t0),
                   (int)s_sawReady.load(), (int)s_sawPlay.load(), s_frames.load());
            return true;
        }
        if (!autoStart && s_sawReady && !manualDone)
        {
            manualDone = true;
            LogStreams(p, true);
            LogFmt(LOG_INFO, "Video: sceAvPlayerStart -> 0x%08X", (unsigned)av.start(p));
        }
        int64_t now = NowMs(), elapsed = now - t0;
        // Waiting for the first data counts only while no byte arrives: the silence limit restarts with every new byte.
        uint64_t bytes = s_reader.fetched.load();
        if (bytes != lastBytes)
        {
            lastBytes = bytes;
            lastProgress = now;
        }
        if (now - lastLog >= 1000)
        {
            int done = 0, busy = 0, need = 0;
            {
                std::lock_guard<std::mutex> lock(s_reader.lock);
                for (uint8_t st : s_reader.state)
                {
                    done += st == BLK_DONE;
                    busy += st == BLK_BUSY;
                }
                need = (int)s_reader.needed.size();
            }
            LogFmt(LOG_INFO, "Video: loading: %llu KB fetched in %lld ms, %d blocks done, %d busy, %d waited for, ready %d, active %d",
                   (unsigned long long)(bytes / 1024), (long long)elapsed, done, busy, need, (int)s_sawReady.load(), (int)av.isActive(p));
            lastLog = now;
        }
        bool active = av.isActive(p);
        if (!active && elapsed > 600)
        {
            if (!inactiveSince)
                inactiveSince = now;
            if (now - inactiveSince >= 500)
            {
                LogFmt(LOG_WARN, "Video: the player stopped by itself after %lld ms (active 0, no ready, no frame)", (long long)elapsed);
                return false;
            }
        }
        else
            inactiveSince = 0;
        if (now - lastProgress > 12000 || elapsed > 90000)
        {
            LogFmt(LOG_WARN, "Video: no sign of life after %lld ms, no data for %lld ms (active %d)", (long long)elapsed, (long long)(now - lastProgress),
                   (int)active);
            return false;
        }
        SleepMs(50);
    }
    return false;
}

bool PlayAttempts();

bool PlayWithFallback()
{
    StartJoinableThread(s_frameThread, "video frames", FrameLoop, 512 * 1024);
    return PlayAttempts();
}

bool PlayAttempts()
{
    // The own player fails the same way twice (a file it can't read): one attempt, then AvPlayer (OpenWorker).
    for (int attempt = 0; attempt < (s_own ? 1 : 2) && s_running; attempt++)
    {
        bool autoStart = false;
        WriteAvMarker(s_streamMode ? "stream" : "file");
        LogFmt(LOG_INFO, "Video: attempt %d of 2: we enable the streams and start", attempt + 1);
        if (PlayerAttempt(autoStart))
            return true;
        StopPlayer();
    }
    return false;
}

void OpenWorker(std::string url, uint64_t size)
{
    LogStep("video: open");
    // Our own player (demux + Videodec2 + Audiodec, ownplayer.hpp) in AvPlayer's place by default: AvPlayer gives ~40 fps of the 1080p60
    // trailers, ours 58-61. avplayer_own=0 keeps AvPlayer; if ours fails to start or shows no frame, AvPlayer takes over (below).
    s_own = DownloadOptionString("avplayer_own") != "0";
    if (s_own)
    {
        if (!s_avRealSaved)
            s_avReal = av, s_avRealSaved = true;
        av = OwnApi();
        LogFmt(LOG_INFO, "Video: own player (our demux + libSceVideodec2 + libSceAudiodec) instead of AvPlayer");
    }
    else if (s_avRealSaved)
        av = s_avReal;
    if (!ResolveAvPlayer())
    {
        SetError("AvPlayer not available");
        return;
    }
    s_reader.url = url;
    s_reader.size = SaneVideoSize(size);
    // download_options.txt avplayer_src=file downloads the MP4 first; the default streams it through AvPlayer's file callbacks.
    // A stream attempt that stopped the app before its first frame leaves the marker: file mode after that.
    std::string src = DownloadOptionString("avplayer_src");
    s_streamMode = src != "file";
    bool staleMarker = false;
    std::string marker = ReadAvMarker(&staleMarker);
    if (staleMarker)
        LogFmt(LOG_INFO, "Video: %s was left by another build: ignored and deleted", kAvMarker);
    if (!marker.empty())
        LogFmt(LOG_WARN, "Video: the last trailer left %s (%s mode): the player stopped the app", kAvMarker, marker.c_str());
    if (s_streamMode && marker == "stream")
    {
        s_streamMode = false;
        LogFmt(LOG_WARN, "Video: stream mode stopped the app last time: using file mode (delete %s to try stream again)", kAvMarker);
    }
    LogFmt(LOG_INFO, "Video: source mode %s", s_streamMode ? "stream (file callbacks)" : "file (downloaded first)");
    std::string firstBlock;
    if (!s_reader.size && !LearnSize(firstBlock))
    {
        SetError("can't read the video (first range)");
        return;
    }
    LogFmt(LOG_INFO, "Video: %s, %llu bytes; %s", url.c_str(), (unsigned long long)s_reader.size, LibcMemoryReport().c_str());
    s_filePath.clear();
    if (s_streamMode)
    {
        if (!StartStream(firstBlock))
        {
            if (s_state != VIDEO_ERROR)
                SetError("can't start the download");
            return;
        }
    }
    else
    {
        s_filePath = kTempFile;
        unlink(kTempFile);
        if (!FetchToFile(s_filePath))
            return;
    }
    if (!s_running)
        return;
    if (!ReserveArenas(s_videoW, s_videoH))
    {
        SetError("not enough memory for the player");
        return;
    }
    bool played = PlayWithFallback();
    if (s_own && played)
    {
        // The own player started: it must show a frame within 15 s (the reader brings data meanwhile), else AvPlayer takes over.
        int64_t t0 = NowMs();
        while (s_running && !s_haveFirstFrame && s_state != VIDEO_ERROR && NowMs() - t0 < 15000)
            SleepMs(20);
        played = s_haveFirstFrame;
        if (!played && s_running)
            LogFmt(LOG_WARN, "Video: the own player showed no frame in 15 s");
    }
    if (s_own && !played && s_running)
    {
        LogFmt(LOG_WARN, "Video: the own player didn't start: AvPlayer instead");
        StopPlayer();
        {
            std::lock_guard<std::mutex> lock(s_ringLock);
            for (RingFrame &r : s_frameRing)
                r.state = RING_FREE;
            s_ringGen++;
        }
        s_own = false;
        av = s_avReal;
        s_sawReady = s_sawPlay = false;
        s_haveFirstFrame = false;
        s_decoderEnded = false;
        s_frames = s_polls = 0;
        if (s_state == VIDEO_ERROR)
            s_state = VIDEO_LOADING;
        ReleaseArenas();
        if (!ResolveAvPlayer() || !ReserveArenas(s_videoW, s_videoH))
        {
            SetError("AvPlayer not available");
            return;
        }
        played = PlayAttempts();
    }
    if (!played)
    {
        unlink(kAvMarker); // it failed cleanly: the app wasn't stopped
        if (s_state != VIDEO_ERROR && s_running)
            SetError("the player stops right after opening the video");
        return;
    }
    StartJoinableThread(s_audioThread, "video audio", AudioLoop, 256 * 1024);
    LogStep("video: playing");
}
} // namespace

bool s_zcSessionOff = false;

void VideoZeroCopyDisable()
{
    s_zcSessionOff = true;
    s_zeroCopy = false;
}

bool VideoZeroCopyProbe(SDL_Renderer *r)
{
    s_zeroCopy = false;
    if (s_zcSessionOff)
        return false;
    std::string opt = DownloadOptionString("avplayer_zerocopy"), optMem = DownloadOptionString("avplayer_mem");
    // 2 (the default with the GPU renderer): GnmDriver converts the frames in place on a compute queue of ours (gnm_video.hpp), checked by
    // the same self-test; anything failing leaves the copy path (frames copied out of WB_ONION, Piglet's passes). 1: the Piglet-only
    // zero-copy experiment. 0: the copy path.
    bool gnm = (opt.empty() || opt == "2") && RenderGpuActive();
    RenderSetGnmVideo(false);
    if (gnm && !GnmVideoInit())
    {
        LogFmt(LOG_WARN, "Video: GNM conversion: GnmDriver not available: copy path");
        return false;
    }
    if (gnm)
        RenderSetGnmVideo(true);
    if (opt != "1" && !gnm)
    {
        LogFmt(LOG_INFO, "Video: zero-copy off (avplayer_zerocopy=%s, renderer %s): copy path", opt.empty() ? "default" : opt.c_str(),
               RenderGpuActive() ? "GPU" : "CPU");
        return false;
    }
    if (!optMem.empty() && atoi(optMem.c_str()) != 1)
        LogFmt(LOG_INFO, "Video: avplayer_mem=%s ignored: avplayer_zerocopy=1 puts the output frames in WC_GARLIC", optMem.c_str());
    // A bad descriptor could fault the GPU: the marker stays if the app stopped inside the test, and the test is skipped from then on
    // (delete the file to try again).
    static const char *const kZcMarker = "/user/data/FPKGi/video_zc_start.txt";
    if (access(kZcMarker, F_OK) == 0)
    {
        LogFmt(LOG_WARN, "Video: zero-copy not tried: %s is there, the test stopped the app last time (delete it to try again)", kZcMarker);
        return false;
    }
    LogStep("video: zero-copy test");
    DirectArena probe;
    if (!probe.Reserve("zero-copy test", 2u << 20, 3) || probe.memType != 3)
    {
        probe.Release();
        LogFmt(LOG_INFO, "Video: zero-copy: no WC_GARLIC memory for the test");
        return false;
    }
    const int pitch = 256;
    uint8_t *y = (uint8_t *)probe.Alloc(256, (size_t)pitch * 32), *uv = (uint8_t *)probe.Alloc(256, (size_t)pitch * 16);
    FILE *marker = fopen(kZcMarker, "w");
    if (marker)
    {
        fputs("zero-copy test in progress\n", marker);
        fclose(marker);
    }
    int err = y && uv ? RenderVideoSelfTestZeroCopy(r, y, uv, pitch) : -1;
    unlink(kZcMarker);
    probe.Release();
    s_zeroCopy = err >= 0 && err <= 6;
    if (gnm && !s_zeroCopy)
    {
        RenderSetGnmVideo(false);
        GnmVideoLogLabels("self-test");
    }
    if (gnm)
        LogFmt(LOG_INFO, "Video: GNM conversion self-test: %s (worst channel error %d)", s_zeroCopy ? "passed, the trailer frames are converted by GnmDriver" : "FAILED, copy path", err);
    LogFmt(s_zeroCopy ? LOG_INFO : LOG_WARN, "Video: zero-copy test: %s", err < 0 ? "the GPU can't read frames in place" : s_zeroCopy ? "passed (worst channel error " : "colours wrong (worst channel error ");
    if (err >= 0)
        LogFmt(LOG_INFO, "Video: zero-copy test: worst channel error %d (limit 6)", err);
    return s_zeroCopy;
}

bool VideoOpen(const std::string &url, uint64_t size, double durationSec, int width, int height)
{
    VideoClose();
    if (s_closeStuck)
    {
        LogFmt(LOG_WARN, "Video: a previous player never stopped: no trailer until the app restarts");
        return false;
    }
    s_videoW = width;
    s_videoH = height;
    s_durationMs = durationSec > 0 ? (int64_t)(durationSec * 1000) : 0;
    {
        std::lock_guard<std::mutex> lock(s_lock);
        s_error.clear();
    }
    s_reader.cancel = false;
    s_reader.fetched = s_reader.requests = 0;
    s_reader.waits = s_reader.waitMs = 0;
    s_reader.waiters = 0;
    s_reader.waitingSince = 0;
    {
        std::lock_guard<std::mutex> lock(s_reader.lock);
        s_reader.state.clear();
        s_reader.needed.clear();
    }
    s_haveFirstFrame = false;
    s_sawReady = s_sawPlay = false;
    s_lastFrameMs = 0;
    s_polls = s_frames = s_lateDropped = s_emptyPolls = 0;
    {
        std::lock_guard<std::mutex> lock(s_ringLock);
        for (RingFrame &r : s_frameRing)
            r.state = RING_FREE;
    }
    s_ringGen++;
    s_decoderEnded = false;
    s_shownPts = 0;
    s_syncNone = false;
    s_pacer.Reset();
    s_endedSince = 0;
    s_haveShown = false;
    s_pacingShown = s_pacingRepeats = s_pacingDrops = 0;
    s_frameRejects = 0;
    s_audioFlush = false;
    s_loadPercent = -1;
    {
        std::lock_guard<std::mutex> lock(s_evDrainLock);
        s_drainReads = 0;
    }
    s_state = VIDEO_LOADING;
    s_running = true;
    LogFmt(LOG_INFO, "Video: open; %s", LibcMemoryReport().c_str());
    StartJoinableThread(s_eventThread, "video events", EventLoop, 256 * 1024);
    // Default (big) stacks: curl and PolarSSL run on these threads.
    if (!StartJoinableThread(s_openThread, "video open", [url, size]() { OpenWorker(url, size); }))
    {
        SetError("thread didn't start");
        return false;
    }
    return true;
}

void VideoClose()
{
    if (s_credLowered)
    {
        SandboxSetCred(s_curCred);
        s_credLowered = false;
    }
    if (!s_running && !s_player)
        return;
    LogStep("video: close");
    int64_t t0 = NowMs();
    s_reader.cancel = true;
    s_running = false;
    if (s_engineRunning)
        cancelDownload = true; // the engine stops and the open thread returns
    JoinThread(s_openThread);
    JoinThread(s_audioThread);
    JoinThread(s_frameThread);
    for (RingFrame &r : s_frameRing)
    {
        free(r.raw);
        r.raw = nullptr;
        r.cap = 0;
        r.state = RING_FREE;
    }
    for (int i = 0; i < kMaxWorkers; i++)
        JoinThread(s_workers[i]);
    s_workersStarted = 0;
    LogFmt(LOG_INFO, "Video: threads stopped in %lld ms", (long long)(NowMs() - t0));
    bool stuck = false;
    if (s_player)
    {
        // Stopped on a helper thread: after a GPU stall (a GNM conversion that never ended) sceAvPlayerStop didn't return and the UI hung.
        // If it isn't back in 3 s the player is left behind with its memory (never unmapped under it) and VideoCloseStuck() says so.
        void *pl = s_player;
        s_player = nullptr;
        std::shared_ptr<std::atomic<int>> done = std::make_shared<std::atomic<int>>(0);
        bool started = StartThread("video stop", [pl, done]() {
            av.stop(pl);
            LogFmt(LOG_INFO, "Video: stopped");
            av.close(pl);
            LogFmt(LOG_INFO, "Video: player closed");
            *done = 1;
        });
        if (!started)
        {
            av.stop(pl);
            av.close(pl);
            *done = 1;
        }
        int64_t tStop = NowMs();
        while (!*done && NowMs() - tStop < 3000)
            SleepMs(5);
        stuck = !*done;
        if (stuck)
            LogFmt(LOG_ERROR, "Video: the player didn't stop in 3 s (GPU stalled?): left behind with its memory");
    }
    s_closeStuck = s_closeStuck || stuck;
    if (!stuck)
        JoinThread(s_eventThread);
    DrainEvents(); // what stop and close recorded
    if (!s_closeStuck)
        ReleaseArenas();
    unlink(kAvMarker); // the player ended without stopping the app
    if (s_reader.fd >= 0)
    {
        close(s_reader.fd);
        s_reader.fd = -1;
    }
    unlink(kTempFile);
    unlink((std::string(kTempFile) + ".resume").c_str());
    unlink((std::string(kTempFile) + ".part").c_str());
    {
        std::lock_guard<std::mutex> lock(s_reader.lock);
        s_reader.state.clear();
        s_reader.needed.clear();
    }
    LogFmt(LOG_INFO, "Video: closed in %lld ms; %llu bytes in %llu requests, %llu waits for blocks (%llu ms); frame memory peak %zu KB, "
                     "left %zu; %s",
           (long long)(NowMs() - t0), (unsigned long long)s_reader.fetched.load(), (unsigned long long)s_reader.requests.load(),
           (unsigned long long)s_reader.waits, (unsigned long long)s_reader.waitMs, s_frameArena.Peak() / 1024, s_frameArena.Used(),
           LibcMemoryReport().c_str());
    s_state = VIDEO_IDLE;
}

bool VideoCloseStuck()
{
    return s_closeStuck;
}

void VideoCounters(int *decoded, int *lateDropped)
{
    *decoded = s_frames.load();
    *lateDropped = s_lateDropped.load();
}

int VideoLoadPercent()
{
    if (s_state != VIDEO_LOADING || s_streamMode)
        return -1;
    if (s_engineRunning)
    {
        int64_t total = totalFileSize.load();
        return total > 0 ? (int)(currentSize.load() * 100 / total) : 0;
    }
    return s_loadPercent.load();
}

bool VideoBuffering(int *percent)
{
    return s_streamMode && s_state == VIDEO_PLAYING && ReaderBuffering(percent);
}

// The frame to put on the display at displayMs (the wall-clock time of the vblank it will appear on): the Pacer (src/pacer.hpp) picks the
// next ready frame in order when its pts has come on our clock, and drops frames only when it is more than 25 ms late. VF_REPEAT when none
// is due (the screen keeps what it shows), VF_NONE before the first frame.
VideoFrameResult VideoFrameAt(int64_t displayMs, VideoFrame &f)
{
    VideoState st = VideoGetState();
    if (st == VIDEO_IDLE || st == VIDEO_ERROR || st == VIDEO_LOADING || st == VIDEO_PAUSED || st == VIDEO_ENDED)
        return s_haveShown ? VF_REPEAT : VF_NONE;
    std::lock_guard<std::mutex> lock(s_ringLock);
    bool ready[kRing], dropped[kRing];
    int64_t pts[kRing];
    int count = 0;
    for (int i = 0; i < kRing; i++)
    {
        ready[i] = s_frameRing[i].state == RING_READY;
        pts[i] = s_frameRing[i].pts;
        count += ready[i];
    }
    if (count == 0)
    {
        // Nothing left to show: the decoder is done (the end of the clip) or behind.
        if (s_decoderEnded.load())
        {
            if (!s_endedSince)
                s_endedSince = NowMs();
            else if (NowMs() - s_endedSince > 300)
                s_state = VIDEO_ENDED;
        }
        s_pacingRepeats += s_haveShown ? 1 : 0;
        return s_haveShown ? VF_REPEAT : VF_NONE;
    }
    s_endedSince = 0;
    // The own player: the video follows the audio as played (its clock advances with the wall clock between AudioOut blocks, at most a
    // block's worth); 40 ms of tolerance, so the pacer's own phase rules decide frame by frame.
    int64_t audioMs = s_audioClockMs.load();
    if (s_own && audioMs >= 0)
    {
        int64_t now = NowMs(), since = now - s_audioClockAt.load();
        if (since >= 0 && since < 200)
            s_pacer.Follow(displayMs, audioMs + std::min<int64_t>(since, 30) + (displayMs - now), 40);
    }
    int chosen = s_pacer.Pick(ready, pts, kRing, displayMs, dropped);
    for (int i = 0; i < kRing; i++)
        if (dropped[i] && ready[i])
        {
            s_frameRing[i].state = RING_FREE;
            s_pacingDrops++;
        }
    if (chosen < 0)
    {
        s_pacingRepeats += s_haveShown ? 1 : 0;
        return s_haveShown ? VF_REPEAT : VF_NONE;
    }
    s_frameRing[chosen].state = RING_INUSE;
    f = s_frameRing[chosen].f;
    s_shownPts = s_frameRing[chosen].pts;
    s_haveShown = true;
    s_pacingShown++;
    return VF_NEW;
}

// The UI is done with the frame handed out (converted and uploaded): its slot is free for the next copy.
void VideoFrameDone()
{
    std::lock_guard<std::mutex> lock(s_ringLock);
    for (RingFrame &r : s_frameRing)
        if (r.state == RING_INUSE)
            r.state = RING_FREE;
}

void VideoPacingStats(int *shown, int *repeats, int *drops)
{
    *shown = s_pacingShown;
    *repeats = s_pacingRepeats;
    *drops = s_pacingDrops;
    s_pacingShown = s_pacingRepeats = s_pacingDrops = 0;
}

void VideoTogglePause()
{
    std::lock_guard<std::mutex> lock(s_playerLock);
    void *player = s_player.load();
    if (!player)
        return;
    if (s_state == VIDEO_PLAYING)
    {
        av.pause(player);
        s_state = VIDEO_PAUSED;
    }
    else if (s_state == VIDEO_PAUSED)
    {
        av.resume(player);
        s_state = VIDEO_PLAYING;
        s_pacer.Rebase();
    }
}

void VideoSeek(int deltaMs)
{
    std::lock_guard<std::mutex> lock(s_playerLock);
    void *player = s_player.load();
    if (!player || (s_state != VIDEO_PLAYING && s_state != VIDEO_PAUSED))
        return;
    // From what is on the screen (the decoder is ahead of it by the ring and the player's own buffers).
    int64_t t = s_shownPts.load() + deltaMs;
    if (t < 0)
        t = 0;
    if (s_durationMs > 0 && t > s_durationMs - 1000)
        t = s_durationMs - 1000;
    s_audioFlush = true;
    s_pacer.Rebase();
    s_decoderEnded = false;
    {
        std::lock_guard<std::mutex> ring(s_ringLock);
        s_ringGen++;
        for (RingFrame &r : s_frameRing)
            if (r.state == RING_READY)
                r.state = RING_FREE;
    }
    int rc = av.jump(player, (uint64_t)t);
    LogFmt(LOG_INFO, "Video: jump to %lld ms: 0x%08X", (long long)t, (unsigned)rc);
}

int64_t VideoPositionMs()
{
    return s_shownPts.load();
}
#endif
