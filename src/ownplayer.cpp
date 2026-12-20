#include "ownplayer.hpp"
#include "download.hpp"
#include "log.hpp"
#include "threads.hpp"
#include "util.hpp"
#include "aac_demux.hpp"
#include "sandbox.hpp"
#include "vdec_mp4.hpp"
#include "videodec2_api.hpp"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <vector>
#include <sys/types.h>
#include <orbis/libkernel.h>
#include <orbis/Sysmodule.h>

using namespace vdecmp4;

namespace
{
struct Api
{
    bool tried = false, ok = false;
    int (*queryCompute)(Vd2ComputeMemory *);
    int (*allocQueue)(const Vd2ComputeConfig *, const Vd2ComputeMemory *, void **);
    int (*releaseQueue)(void *);
    int (*queryDecoder)(const Vd2DecoderConfig *, Vd2DecoderMemory *);
    int (*create)(const Vd2DecoderConfig *, const Vd2DecoderMemory *, void **);
    int (*destroy)(void *);
    int (*decode)(void *, const VdInput *, Vd2FrameBuffer *, Vd2Output *);
    int (*flush)(void *, Vd2FrameBuffer *, Vd2Output *);
    int (*reset)(void *);
    int (*pictureInfo)(const Vd2Output *, void *, void *);
} vd;

bool Resolve()
{
    if (vd.tried)
        return vd.ok;
    vd.tried = true;
    // Through the system module loader first, as AvPlayer does (it brings libSceVdecCore & co. up; a bare sceKernelLoadStartModule
    // before any AvPlayer trailer crashed in the first Videodec2 call).
    int sm = sceSysmoduleLoadModule(ORBIS_SYSMODULE_VIDEODEC2);
    LogFmt(LOG_INFO, "Own player: sysmodule VIDEODEC2 -> 0x%08X", (unsigned)sm);
    int h = (int)sceKernelLoadStartModule("/system/common/lib/libSceVideodec2.sprx", 0, nullptr, 0, nullptr, nullptr);
    auto sym = [&](const char *name, void *dst) {
        void *addr = nullptr;
        if (h < 0 || sceKernelDlsym(h, name, &addr) != 0)
            addr = nullptr;
        memcpy(dst, &addr, sizeof(addr));
        return addr != nullptr;
    };
    vd.ok = h >= 0 && sym("sceVideodec2QueryComputeMemoryInfo", &vd.queryCompute) && sym("sceVideodec2AllocateComputeQueue", &vd.allocQueue) &&
            sym("sceVideodec2ReleaseComputeQueue", &vd.releaseQueue) && sym("sceVideodec2QueryDecoderMemoryInfo", &vd.queryDecoder) &&
            sym("sceVideodec2CreateDecoder", &vd.create) && sym("sceVideodec2DeleteDecoder", &vd.destroy) && sym("sceVideodec2Decode", &vd.decode) &&
            sym("sceVideodec2Flush", &vd.flush) && sym("sceVideodec2Reset", &vd.reset) && sym("sceVideodec2GetPictureInfo", &vd.pictureInfo);
    LogFmt(vd.ok ? LOG_INFO : LOG_ERROR, "Own player: libSceVideodec2.sprx 0x%08X: %s", (unsigned)h, vd.ok ? "ready" : "unusable");
    return vd.ok;
}

// libSceAudiodec, our own declarations of its public structures (layouts observed on the console's firmware).
struct AdAuInfo
{
    uint32_t size;
    void *au;
    uint32_t auSize;
};
struct AdPcmItem
{
    uint32_t size;
    void *pcm;
    uint32_t pcmSize;
};
struct AdCtrl
{
    void *param;
    void *bsiInfo;
    AdAuInfo *auInfo;
    AdPcmItem *pcmItem;
};
struct AdParamM4aac
{
    uint32_t size;
    int32_t bwPcm;          // 1 = 16-bit
    uint32_t configNumber;  // 1 = ADTS, 2 = raw
    uint32_t samplingFreqIndex;
    uint32_t maxChannels;
    uint32_t enableHeaac;
};
struct AdM4aacInfo
{
    uint32_t size;
    uint32_t samplingFreq, channels, heaac;
    int32_t result;
};
const uint32_t kAudiodecM4aac = 3;

struct AudioApi
{
    bool tried = false, ok = false;
    int (*init)(uint32_t);
    int (*create)(AdCtrl *, uint32_t);
    int (*destroy)(int32_t);
    int (*decode)(int32_t, AdCtrl *);
    int (*clear)(int32_t);
} ad;

// libSceAudiodec with the M4AAC backend: the system modules AvPlayer needs (AUDIODEC, AUDIODEC_CPU, AUDIODEC_CPU_M4AAC, after libSceAjm), then
// the library by name. Its InitLibrary fails (0x807F0000) while the sandbox escape's capability bits 62/60 are set: lowered around it.
bool ResolveAudio()
{
    if (ad.tried)
        return ad.ok;
    ad.tried = true;
    sceKernelLoadStartModule("/system/common/lib/libSceAjm.sprx", 0, nullptr, 0, nullptr, nullptr);
    sceSysmoduleLoadModule(ORBIS_SYSMODULE_AUDIODEC);
    sceSysmoduleLoadModule(ORBIS_SYSMODULE_AUDIODEC_CPU);
    sceSysmoduleLoadModule(ORBIS_SYSMODULE_AUDIODEC_CPU_M4AAC);
    int h = (int)sceKernelLoadStartModule("/system/common/lib/libSceAudiodec.sprx", 0, nullptr, 0, nullptr, nullptr);
    auto sym = [&](const char *name, void *dst) {
        void *addr = nullptr;
        if (h < 0 || sceKernelDlsym(h, name, &addr) != 0)
            addr = nullptr;
        memcpy(dst, &addr, sizeof(addr));
        return addr != nullptr;
    };
    ad.ok = h >= 0 && sym("sceAudiodecInitLibrary", &ad.init) && sym("sceAudiodecCreateDecoder", &ad.create) &&
            sym("sceAudiodecDeleteDecoder", &ad.destroy) && sym("sceAudiodecDecode", &ad.decode) && sym("sceAudiodecClearContext", &ad.clear);
    int rc = -1;
    if (ad.ok)
    {
        SandboxCred cur, low;
        bool lowered = SandboxGetCred(cur);
        if (lowered)
        {
            low = cur;
            low.caps0 &= ~((1ULL << 62) | (1ULL << 60));
            lowered = SandboxSetCred(low);
        }
        rc = ad.init(kAudiodecM4aac);
        if (lowered)
            SandboxSetCred(cur);
        ad.ok = rc >= 0;
    }
    LogFmt(ad.ok ? LOG_INFO : LOG_WARN, "Own player: libSceAudiodec.sprx 0x%08X, M4AAC init 0x%08X: %s", (unsigned)h, (unsigned)rc,
           ad.ok ? "ready" : "no audio");
    return ad.ok;
}

typedef int (*AllocDirectFn)(off_t, off_t, size_t, size_t, int, off_t *);
typedef int (*MapDirectFn)(void **, size_t, int, int, off_t, size_t);

struct Block
{
    void *addr;
    size_t size;
    off_t phys;
};

enum
{
    FB_FREE,
    FB_DECODER, // accepted by the decoder: it will hold a picture
    FB_READY,   // a decoded picture, queued for the UI
    FB_OUT,     // handed out (GetVideo) until the next GetVideo
};

// Output frames. The picture corruption seen with 10 (and far worse in the 4-buffer benchmark) looks like a buffer handed back to the decoder
// while it still uses the picture in it: 20, and the free one given is always the one freed longest ago (own_buffers to change, 8..24).
const int kBuffersMax = 24;
const size_t kReadyMax = 4; // decoded frames queued ahead of the UI
// Access units go round a ring: with its pipeline the decoder still reads an access unit after Decode returned (AvPlayer keeps a set of
// 3 MB input buffers for it); one buffer rewritten for every sample is what broke the reference pictures in 1a4ddba5..f112d9bf.
const int kAuRing = 16;

struct Ready
{
    int buffer;
    int64_t ptsMs;
    uint64_t outUs; // when the decoder reported it
    uint32_t width, height, pitch, cropRight, cropBottom;
    bool fullRange;
};

struct Player
{
    OwnPlayer::Io io;
    int fd = -1;
    uint64_t fileSize = 0;
    Track track;
    std::vector<Sample> samples;
    uint64_t durationMs = 0;
    std::vector<Block> mem;
    void *queue = nullptr, *dec = nullptr;
    int nBuffers = 20;
    uint8_t *frames[kBuffersMax] = {};
    uint64_t freedAt[kBuffersMax] = {}; // order of release (LRU)
    uint64_t releases = 0;
    size_t frameSize = 0;
    int state[kBuffersMax] = {};
    std::deque<Ready> ready;
    int out = -1;
    std::mutex lock;
    ThreadHandle thread;
    std::atomic<bool> running{false}, paused{false}, ended{false}, stopSent{false};
    std::atomic<int64_t> seekTo{-1};
    // Seek generations: Jump bumps gen; the decode thread takes it as decGen once it has reset the decoder for it. Pictures come out
    // only while the two agree, so nothing decoded before a jump (queued, or still in the decoder's pipeline) is shown after it: a backward
    // jump used to show one old picture whose pts made the pacer drop every new one ("-10 s" froze the picture).
    std::atomic<uint32_t> gen{0};
    uint32_t decGen = 0; // decode thread
    // After a jump: pictures before the target are decoded (they are references) but not shown; the time to reach it is logged.
    int64_t seekTarget = -1;   // decode thread
    uint64_t seekStartUs = 0;
    int seekSkipped = 0;
    int seekDisposed = 0; // pictures not even decoded (non-reference, before the target)
    uint64_t seekReadUs = 0, seekDecodeUs = 0, seekWaitUs = 0, seekDecodeMax = 0; // where the catch-up time went
    int seekFed = 0;
    std::atomic<uint64_t> current{0};
    uint8_t *auRing[kAuRing] = {};
    size_t auCap = 0;
    int auNext = 0;
    std::vector<uint8_t> sample;
    uint64_t hash = 0xCBF29CE484222325ull;
    uint64_t failSince = 0; // the current sample's reads have failed since
    int64_t ageUs = 20000;
    bool dropErrors = true;
    int seekMode = 2; // own_seek: 0 exact, 1 key, 2 near (default: the owner's choice)
    int dropped = 0;
    uint32_t depth = 6;
    int gpuMemType = 0;
    int threadPrio = 0;        // own_prio: our decode thread (0 = inherited)
    int vdecPrio = -1;         // own_vdec_prio: the decoder's own threads (cpuThreadPriority; -1 = inherited)
    uint64_t vdecAffinity = 0; // own_vdec_affinity (hex): the decoder's threads (0 = inherited)
    int vdecPipe = 1, vdecQueue = 5; // own_vdec_pipe / own_vdec_queue: the decoder's compute queue
    int32_t dpbFrames = -1;
    int behind = 2;
    int64_t lastOutPts = -1;
    int backwards = 0;
    // audio
    aacdemux::Demuxer aac;
    bool audio = false;
    int32_t adHandle = -1;
    ThreadHandle audioThread;
    struct Packet
    {
        std::vector<int16_t> pcm;
        uint32_t frames, channels, rate;
        uint64_t ptsMs;
    };
    std::deque<Packet> audioQueue; // under lock
    Packet audioOut;               // handed out by GetAudio
    std::atomic<int64_t> audioSeek{-1};
    int audioErrors = 0, audioPackets = 0;
    // statistics
    int decoded = 0, errors = 0;
    uint64_t decodeUs = 0, readUs = 0;
};

uint64_t NowUs()
{
    return sceKernelGetProcessTime();
}

uint8_t *Direct(Player &p, size_t size, int type, size_t align)
{
    size = (size + 0x3FFF) & ~(size_t)0x3FFF;
    off_t phys = 0;
    void *addr = nullptr;
    int rc = ((AllocDirectFn)(void *)sceKernelAllocateDirectMemory)(0, (off_t)sceKernelGetDirectMemorySize(), size, align, type, &phys);
    if (rc == 0)
        rc = ((MapDirectFn)(void *)sceKernelMapDirectMemory)(&addr, size, 0x33, 0, phys, align);
    if (rc != 0)
    {
        LogFmt(LOG_ERROR, "Own player: %zu KB of direct memory type %d: 0x%08X", size >> 10, type, (unsigned)rc);
        if (phys && !addr)
            sceKernelReleaseDirectMemory(phys, size);
        return nullptr;
    }
    p.mem.push_back({addr, size, phys});
    return (uint8_t *)addr;
}

bool ReadAt(Player &p, uint64_t pos, void *dst, uint32_t len)
{
    if (p.io.readOffset)
    {
        uint32_t done = 0;
        while (done < len)
        {
            int n = p.io.readOffset(p.io.fileObject, (uint8_t *)dst + done, pos + done, len - done);
            if (n <= 0)
                return false;
            done += (uint32_t)n;
        }
        return true;
    }
    return p.fd >= 0 && pread(p.fd, dst, len, (off_t)pos) == (ssize_t)len;
}

void Event(Player &p, int32_t id)
{
    if (p.io.event)
        p.io.event(p.io.eventObject, id, 0, nullptr);
}

// The output picture: which of our buffers, its time (the sample index we attached), its size and crop.
void TakeOutput(Player &p, const Vd2Output &o)
{
    if (p.decGen != p.gen.load())
        return; // decoded before a jump the decode thread hasn't handled yet: its buffer is freed with the reset
    int b = -1;
    for (int i = 0; i < p.nBuffers; i++)
        if (p.frames[i] == o.frameBuffer)
            b = i;
    if (b < 0)
    {
        LogFmt(LOG_WARN, "Own player: a picture in a buffer that isn't ours (%p)", o.frameBuffer);
        return;
    }
    uint8_t pic[2][VD2_PIC_SIZE];
    memset(pic, 0, sizeof(pic));
    uint64_t size = VD2_PIC_SIZE;
    memcpy(pic[0], &size, 8);
    memcpy(pic[1], &size, 8);
    uint64_t attached = 0;
    uint32_t crop[4] = {0, 0, 0, 0};
    if (vd.pictureInfo(&o, pic[0], pic[1]) >= 0)
    {
        memcpy(&attached, pic[0] + VD2_PIC_ATTACHED, 8);
        memcpy(crop, pic[0] + VD2_PIC_CROP_LEFT, 16);
    }
    Ready r;
    r.buffer = b;
    r.outUs = NowUs();
    r.ptsMs = attached < p.samples.size() ? p.samples[attached].ptsMs : 0;
    r.width = o.width, r.height = o.height, r.pitch = o.pitch ? o.pitch : o.width;
    // The picture info gives the crop in pixels already (8 rows at the bottom of 1088 for 1080p; doubling it gave 1072 visible rows)
    r.cropRight = crop[1], r.cropBottom = crop[3];
    if (r.cropBottom >= r.height)
        r.cropBottom = 0;
    if (r.cropRight >= r.width)
        r.cropRight = 0;
    r.fullRange = pic[0][VD2_PIC_FULL_RANGE] != 0;
    if (p.seekTarget >= 0)
    {
        if (r.ptsMs < p.seekTarget)
        {
            // Between the sync sample and the jump's target: decoded for the pictures after it, never shown.
            std::lock_guard<std::mutex> lock(p.lock);
            p.state[b] = FB_FREE;
            p.freedAt[b] = ++p.releases;
            p.seekSkipped++;
            return;
        }
        LogFmt(LOG_INFO, "Own player: jump reached %lld ms (picture at %lld ms) in %.0f ms: %d reference pictures decoded and not shown, %d others not decoded; "
                         "%d samples fed: read %.0f ms, decode calls %.0f ms (max %.1f), waiting for a buffer %.0f ms",
               (long long)p.seekTarget, (long long)r.ptsMs, (NowUs() - p.seekStartUs) / 1000.0, p.seekSkipped, p.seekDisposed, p.seekFed,
               p.seekReadUs / 1000.0, p.seekDecodeUs / 1000.0, p.seekDecodeMax / 1000.0, p.seekWaitUs / 1000.0);
        p.seekTarget = -1;
    }
    p.errors += o.isError ? 1 : 0;
    if (o.isError && p.dropErrors)
    {
        // own_drop_errors (default 1): a picture the decoder flags as broken isn't shown (the one before stays); its buffer is free again.
        std::lock_guard<std::mutex> lock(p.lock);
        p.state[b] = FB_FREE;
        p.freedAt[b] = ++p.releases;
        p.dropped++;
        return;
    }
    if (p.decoded++ == 0)
        LogFmt(LOG_INFO, "Own player: first picture %ux%u pitch %u, crop right %u bottom %u, %zu bytes, sample %llu, error %d", r.width, r.height, r.pitch,
               r.cropRight, r.cropBottom, o.frameBufferSize, (unsigned long long)attached, o.isError ? 1 : 0);
    std::lock_guard<std::mutex> lock(p.lock);
    p.state[b] = FB_READY;
    p.ready.push_back(r);
}

int FreeBuffer(Player &p)
{
    std::lock_guard<std::mutex> lock(p.lock);
    int best = -1;
    for (int i = 0; i < p.nBuffers; i++)
        if (p.state[i] == FB_FREE && (best < 0 || p.freedAt[i] < p.freedAt[best]))
            best = i;
    return best;
}

bool IsDisposable(const uint8_t *data, uint32_t size, int lengthSize);

void DecodeLoop(Player *pp)
{
    Player &p = *pp;
    if (p.threadPrio >= 256 && p.threadPrio <= 767)
        LogFmt(LOG_INFO, "Own player: decode thread priority %d -> 0x%08X", p.threadPrio, (unsigned)scePthreadSetprio(scePthreadSelf(), p.threadPrio));
    size_t next = 0;
    bool flushed = false;
    uint64_t statSince = NowUs();
    int statFrames = 0;
    while (p.running)
    {
        int64_t seek = p.seekTo.exchange(-1);
        if (seek >= 0)
        {
            p.decGen = p.gen.load();
            p.seekTarget = seek;
            p.seekStartUs = NowUs();
            p.seekSkipped = 0;
            p.seekDisposed = 0;
            p.seekReadUs = p.seekDecodeUs = p.seekWaitUs = p.seekDecodeMax = 0;
            p.seekFed = 0;
            vd.reset(p.dec);
            {
                std::lock_guard<std::mutex> lock(p.lock);
                p.ready.clear();
                for (int i = 0; i < p.nBuffers; i++)
                    if (p.state[i] != FB_OUT)
                        p.state[i] = FB_FREE;
            }
            size_t to = 0;
            for (size_t i = 0; i < p.samples.size() && p.samples[i].ptsMs <= seek; i++)
                if (p.samples[i].sync)
                    to = i;
            next = to;
            flushed = false;
            {
                std::lock_guard<std::mutex> lock(p.lock);
                p.lastOutPts = -1;
            }
            p.ended = false;
            p.stopSent = false;
            LogFmt(LOG_INFO, "Own player: jump to %lld ms: from sample %zu (sync, %lld ms)", (long long)seek, to, (long long)p.samples[to].ptsMs);
        }
        bool full;
        {
            std::lock_guard<std::mutex> lock(p.lock);
            full = p.ready.size() >= kReadyMax;
        }
        if (full)
        {
            SleepMs(2);
            continue;
        }
        if (next >= p.samples.size())
        {
            if (!flushed)
            {
                flushed = true;
                for (int k = 0; k < 32; k++)
                {
                    int b = FreeBuffer(p);
                    if (b < 0)
                        break;
                    Vd2FrameBuffer f = {sizeof(Vd2FrameBuffer), p.frames[b], p.frameSize, false};
                    Vd2Output o;
                    memset(&o, 0, sizeof(o));
                    o.thisSize = sizeof(o);
                    vd.flush(p.dec, &f, &o);
                    if (f.isAccepted)
                    {
                        std::lock_guard<std::mutex> lock(p.lock);
                        p.state[b] = FB_DECODER;
                    }
                    if (!o.isValid)
                        break;
                    TakeOutput(p, o);
                }
                p.ended = true;
                LogFmt(LOG_INFO, "Own player: all %zu samples decoded (%d pictures, %d flagged as errors)", p.samples.size(), p.decoded, p.errors);
            }
            bool drained;
            {
                std::lock_guard<std::mutex> lock(p.lock);
                drained = p.ready.empty();
            }
            if (drained && !p.stopSent.exchange(true))
                Event(p, 0x01);
            SleepMs(10);
            continue;
        }
        int b = FreeBuffer(p);
        if (b < 0)
        {
            uint64_t w0 = NowUs();
            SleepMs(1); // every output buffer is queued or shown: the UI is behind
            if (p.seekTarget >= 0)
                p.seekWaitUs += NowUs() - w0;
            continue;
        }
        const Sample &s = p.samples[next];
        uint64_t t0 = NowUs();
        p.sample.resize(s.size);
        if (!ReadAt(p, s.offset, p.sample.data(), s.size))
        {
            if (!p.running)
                break;
            // Never skipped while it may still come (the reader fetches a failed block again for ~30 s): a missing sample breaks every
            // picture that refers to it. After 40 s the samples up to the next sync sample are given up (logged), and decoding goes on there.
            if (!p.failSince)
                p.failSince = NowUs();
            static int s_fails = 0;
            if (s_fails++ % 50 == 0)
                LogFmt(LOG_WARN, "Own player: sample %zu (%u bytes at %llu) can't be read (%d failed reads)", next, s.size, (unsigned long long)s.offset,
                       s_fails);
            if (NowUs() - p.failSince > 40000000)
            {
                size_t to = next + 1;
                while (to < p.samples.size() && !p.samples[to].sync)
                    to++;
                LogFmt(LOG_ERROR, "Own player: samples %zu..%zu skipped (sample %zu unreadable for 40 s): going on at %s %zu", next, to - 1, next,
                       to < p.samples.size() ? "sync sample" : "the end,", to);
                next = to;
                p.failSince = 0;
                continue;
            }
            SleepMs(200);
            continue;
        }
        // Catching up after a jump: a picture before the target that no other picture refers to (every slice NAL has nal_ref_idc 0) is never
        // shown, so it isn't decoded at all; only the reference pictures on the way are.
        if (p.seekTarget >= 0 && s.ptsMs < p.seekTarget && IsDisposable(p.sample.data(), s.size, p.track.lengthSize))
        {
            p.seekDisposed++;
            next++;
            continue;
        }
        uint64_t t1 = NowUs();
        if (p.failSince)
        {
            LogFmt(LOG_INFO, "Own player: sample %zu read after %.1f s of failures", next, (t1 - p.failSince) / 1e6);
            p.failSince = 0;
        }
        // AnnexB works on the whole file's offsets: give it the sample as a one-sample "file".
        Sample local = s;
        local.offset = 0;
        VdInput in;
        memset(&in, 0, sizeof(in));
        in.thisSize = sizeof(in);
        uint8_t *au = p.auRing[p.auNext];
        p.auNext = (p.auNext + 1) % kAuRing;
        in.au = au;
        in.auSize = AnnexB(p.track, p.sample.data(), local, au, p.auCap);
        if (!in.auSize)
        {
            LogFmt(LOG_ERROR, "Own player: sample %zu (%u bytes) doesn't fit an access unit buffer of %zu bytes: skipped", next, s.size, p.auCap);
            next++;
            continue;
        }
        in.pts = in.dts = ~0ull;
        in.attached = next;
        Vd2FrameBuffer f = {sizeof(Vd2FrameBuffer), p.frames[b], p.frameSize, false};
        Vd2Output o;
        memset(&o, 0, sizeof(o));
        o.thisSize = sizeof(o);
        if (next < 300)
        {
            for (size_t k = 0; k < in.auSize; k++)
                p.hash = (p.hash ^ au[k]) * 0x100000001B3ull;
            if (next == 299)
                LogFmt(LOG_INFO, "Own player: FNV-1a 64 of the first 300 access units as fed to the decoder: %016llX (host, from the same MP4: %s)",
                       (unsigned long long)p.hash, "see tests/vdec_mp4_test.cpp");
        }
        int rc = vd.decode(p.dec, &in, &f, &o);
        uint64_t t2 = NowUs();
        p.readUs += t1 - t0, p.decodeUs += t2 - t1;
        if (p.seekTarget >= 0)
        {
            p.seekReadUs += t1 - t0, p.seekDecodeUs += t2 - t1, p.seekFed++;
            p.seekDecodeMax = t2 - t1 > p.seekDecodeMax ? t2 - t1 : p.seekDecodeMax;
        }
        if (f.isAccepted)
        {
            std::lock_guard<std::mutex> lock(p.lock);
            p.state[b] = FB_DECODER;
        }
        if (rc < 0)
        {
            static int s_logged = 0;
            if (s_logged++ < 5)
                LogFmt(LOG_WARN, "Own player: sceVideodec2Decode of sample %zu -> 0x%08X", next, (unsigned)rc);
        }
        if (o.isValid)
        {
            TakeOutput(p, o);
            statFrames++;
        }
        next++;
        uint64_t now = NowUs();
        if (now - statSince >= 1000000)
        {
            LogFmt(LOG_INFO, "Own player: %d pictures/s, read %.2f ms/sample, decode call %.2f ms/sample, %d flagged as errors so far (%d dropped), %d out of display order",
                   statFrames, statFrames ? p.readUs / 1000.0 / statFrames : 0.0, statFrames ? p.decodeUs / 1000.0 / statFrames : 0.0, p.errors, p.dropped, p.backwards);
            statSince = now, statFrames = 0, p.readUs = p.decodeUs = 0;
        }
    }
}

// True when every coded slice in the sample (NAL types 1 and 5) has nal_ref_idc 0: no other picture refers to it.
bool IsDisposable(const uint8_t *data, uint32_t size, int lengthSize)
{
    const uint8_t *p = data, *e = data + size;
    bool slice = false;
    while (e - p > lengthSize)
    {
        uint32_t len = 0;
        for (int i = 0; i < lengthSize; i++)
            len = len << 8 | p[i];
        p += lengthSize;
        if (len == 0 || len > (uint32_t)(e - p))
            return false;
        int type = p[0] & 31, refIdc = (p[0] >> 5) & 3;
        if (type == 1 || type == 5)
        {
            if (refIdc != 0)
                return false;
            slice = true;
        }
        p += len;
    }
    return slice;
}

bool AacRead(void *user, uint64_t offset, void *dst, uint32_t len)
{
    return ReadAt(*(Player *)user, offset, dst, len);
}

// The AAC track: ADTS frames through the decoder, ~0.7 s of PCM queued ahead (32 packets of 1024 frames).
void AudioLoop(Player *pp)
{
    Player &p = *pp;
    std::vector<uint8_t> au(8192);
    std::vector<int16_t> pcm(2048 * 8);
    AdM4aacInfo info;
    AdAuInfo auInfo;
    AdPcmItem pcmItem;
    AdCtrl ctrl;
    aacdemux::Frame f;
    bool ended = false;
    while (p.running)
    {
        int64_t seek = p.audioSeek.exchange(-1);
        if (seek >= 0)
        {
            p.aac.SeekMs(seek);
            ad.clear(p.adHandle);
            {
                std::lock_guard<std::mutex> lock(p.lock);
                p.audioQueue.clear();
            }
            ended = false;
        }
        size_t queued;
        {
            std::lock_guard<std::mutex> lock(p.lock);
            queued = p.audioQueue.size();
        }
        if (queued >= 32 || ended)
        {
            SleepMs(5);
            continue;
        }
        if (!p.aac.Next(&f))
        {
            ended = true;
            continue;
        }
        uint32_t len = 0;
        if (!p.aac.ReadAdtsFrame(f, au.data(), (uint32_t)au.size(), &len))
        {
            if (p.audioErrors++ < 5)
                LogFmt(LOG_WARN, "Own player: AAC frame %u (%u bytes) can't be read", f.index, f.size);
            SleepMs(100);
            continue;
        }
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        auInfo = {sizeof(auInfo), au.data(), len};
        pcmItem = {sizeof(pcmItem), pcm.data(), (uint32_t)(pcm.size() * 2)};
        ctrl = {nullptr, &info, &auInfo, &pcmItem};
        AdParamM4aac param = {sizeof(AdParamM4aac), 1, 1, p.aac.Info().sampleRateIndex, 2, 1};
        ctrl.param = &param;
        int rc = ad.decode(p.adHandle, &ctrl);
        if (rc < 0 || !info.channels || !pcmItem.pcmSize)
        {
            if (p.audioErrors++ < 5)
                LogFmt(LOG_WARN, "Own player: sceAudiodecDecode of AAC frame %u -> 0x%08X (result %d, %u ch, %u bytes)", f.index, (unsigned)rc, info.result,
                       info.channels, pcmItem.pcmSize);
            continue;
        }
        Player::Packet pk;
        pk.channels = info.channels;
        pk.rate = info.samplingFreq ? info.samplingFreq : p.aac.Info().outSampleRate;
        pk.frames = pcmItem.pcmSize / (2 * info.channels);
        pk.pcm.assign(pcm.data(), pcm.data() + pk.frames * info.channels);
        pk.ptsMs = f.ptsMs < 0 ? 0 : (uint64_t)f.ptsMs;
        if (p.audioPackets++ == 0)
            LogFmt(LOG_INFO, "Own player: first AAC packet: %u ch, %u Hz, %u frames, pts %llu ms", pk.channels, pk.rate, pk.frames,
                   (unsigned long long)pk.ptsMs);
        std::lock_guard<std::mutex> lock(p.lock);
        p.audioQueue.push_back(std::move(pk));
    }
}

// The AAC track and its decoder, if there are both: false (logged) means a silent trailer.
bool OpenAudio(Player &p)
{
    aacdemux::Reader r = {AacRead, &p, p.fileSize};
    aacdemux::Status st = p.aac.Open(r);
    if (st != aacdemux::kOk)
    {
        LogFmt(LOG_WARN, "Own player: no AAC track (%s): no sound", aacdemux::StatusName(st));
        return false;
    }
    const aacdemux::TrackInfo &ti = p.aac.Info();
    if (!ti.adtsPossible || !ResolveAudio())
    {
        LogFmt(LOG_WARN, "Own player: AAC (object type %u, %u Hz, %u ch) can't be decoded here: no sound", ti.audioObjectType, ti.sampleRate, ti.channels);
        return false;
    }
    AdM4aacInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    AdParamM4aac param = {sizeof(AdParamM4aac), 1, 1, ti.sampleRateIndex, 2, 1};
    AdCtrl ctrl = {&param, &info, nullptr, nullptr};
    SandboxCred cur, low;
    bool lowered = SandboxGetCred(cur);
    if (lowered)
    {
        low = cur;
        low.caps0 &= ~((1ULL << 62) | (1ULL << 60));
        lowered = SandboxSetCred(low);
    }
    int h = ad.create(&ctrl, kAudiodecM4aac);
    if (lowered)
        SandboxSetCred(cur);
    LogFmt(h >= 0 ? LOG_INFO : LOG_WARN, "Own player: AAC track: object type %u, %u Hz (out %u), %u ch, %u frames, %u ms; M4AAC decoder -> 0x%08X",
           ti.audioObjectType, ti.sampleRate, ti.outSampleRate, ti.channels, ti.frameCount, ti.durationMs, (unsigned)h);
    if (h < 0)
        return false;
    p.adHandle = h;
    return true;
}

bool LoadMoov(Player &p)
{
    uint64_t at = 0, size = 0;
    if (!FindMoov(p.fileSize, 64u << 20, [&p](uint64_t pos, void *dst, uint32_t len) { return ReadAt(p, pos, dst, len); }, at, size))
        return false;
    std::vector<uint8_t> moov((size_t)size);
    if (!ReadAt(p, at, moov.data(), (uint32_t)size))
        return false;
    Track none;
    std::vector<Track> tracks;
    Walk(moov.data(), moov.data() + moov.size(), none, tracks);
    if (tracks.empty() || tracks[0].sps.empty() || tracks[0].pps.empty())
        return false;
    p.track = tracks[0];
    return true;
}

void FreeAll(Player &p)
{
    for (Block &b : p.mem)
    {
        sceKernelMunmap(b.addr, b.size);
        sceKernelReleaseDirectMemory(b.phys, b.size);
    }
    p.mem.clear();
}
} // namespace

namespace OwnPlayer
{
void *Create(const Io &io)
{
    if (!Resolve())
        return nullptr;
    Player *p = new Player();
    p->io = io;
    std::string age = DownloadOptionString("own_age_ms"), behind = DownloadOptionString("own_behind");
    if (!age.empty())
        p->ageUs = (int64_t)atoi(age.c_str()) * 1000;
    if (!behind.empty())
        p->behind = atoi(behind.c_str());
    std::string sm = DownloadOptionString("own_seek");
    p->seekMode = sm == "key" ? 1 : sm == "exact" ? 0 : 2;
    std::string de = DownloadOptionString("own_drop_errors"), dp = DownloadOptionString("own_depth");
    p->dropErrors = de != "0";
    if (!dp.empty())
        p->depth = (uint32_t)(atoi(dp.c_str()) < 1 ? 1 : atoi(dp.c_str()) > 8 ? 8 : atoi(dp.c_str()));
    std::string tp = DownloadOptionString("own_prio"), vp = DownloadOptionString("own_vdec_prio"), va = DownloadOptionString("own_vdec_affinity"),
                vpipe = DownloadOptionString("own_vdec_pipe"), vq = DownloadOptionString("own_vdec_queue");
    if (!tp.empty())
        p->threadPrio = atoi(tp.c_str());
    if (!vp.empty())
        p->vdecPrio = atoi(vp.c_str());
    if (!va.empty())
        p->vdecAffinity = strtoull(va.c_str(), nullptr, 16);
    if (!vpipe.empty())
        p->vdecPipe = atoi(vpipe.c_str());
    if (!vq.empty())
        p->vdecQueue = atoi(vq.c_str());
    std::string gm = DownloadOptionString("own_gpu_mem"), db = DownloadOptionString("own_dpb");
    p->gpuMemType = gm == "3" ? 3 : 0;
    if (!db.empty())
        p->dpbFrames = atoi(db.c_str()) < 1 ? -1 : atoi(db.c_str()) > 16 ? 16 : atoi(db.c_str());
    std::string nb = DownloadOptionString("own_buffers");
    if (!nb.empty())
        p->nBuffers = atoi(nb.c_str()) < 8 ? 8 : atoi(nb.c_str()) > kBuffersMax ? kBuffersMax : atoi(nb.c_str());
    LogFmt(LOG_INFO, "Own player: a picture goes out after %lld ms or with %d behind it (own_age_ms / own_behind)", (long long)(p->ageUs / 1000), p->behind);
    return p;
}

int AddSource(void *h, const char *path)
{
    Player &p = *(Player *)h;
    uint64_t t0 = NowUs();
    if (p.io.readOffset)
        p.fileSize = p.io.size ? p.io.size(p.io.fileObject) : 0;
    else
    {
        p.fd = open(path, O_RDONLY);
        p.fileSize = p.fd >= 0 ? (uint64_t)lseek(p.fd, 0, SEEK_END) : 0;
    }
    if (!p.fileSize || !LoadMoov(p))
    {
        LogFmt(LOG_ERROR, "Own player: no H.264 track found (%llu bytes)", (unsigned long long)p.fileSize);
        return -1;
    }
    p.samples = Samples(p.track, p.fileSize);
    for (const Sample &s : p.samples)
        p.durationMs = (uint64_t)s.ptsMs > p.durationMs ? (uint64_t)s.ptsMs : p.durationMs;
    int syncs = 0;
    for (const Sample &s : p.samples)
        syncs += s.sync;
    LogFmt(LOG_INFO, "Own player: H.264 profile %d level %d, %zu samples (%d sync), %llu ms, timescale %u; moov read in %llu ms", p.track.profile,
           p.track.level, p.samples.size(), syncs, (unsigned long long)p.durationMs, p.track.timescale, (unsigned long long)(NowUs() - t0) / 1000);
    if (p.samples.empty())
        return -1;

    Vd2ComputeMemory cm;
    memset(&cm, 0, sizeof(cm));
    cm.thisSize = sizeof(cm);
    int rc = vd.queryCompute(&cm);
    cm.cpuGpu = rc >= 0 ? Direct(p, cm.cpuGpuSize, 0, 0x10000) : nullptr;
    Vd2ComputeConfig cc;
    memset(&cc, 0, sizeof(cc));
    cc.thisSize = sizeof(cc);
    cc.pipe = (uint16_t)p.vdecPipe, cc.queue = (uint16_t)p.vdecQueue; // default 1/5: away from AvPlayer's 0/0 and our conversion's 6/7
    rc = cm.cpuGpu ? vd.allocQueue(&cc, &cm, &p.queue) : -1;
    if (rc < 0)
    {
        LogFmt(LOG_ERROR, "Own player: Videodec2 compute queue -> 0x%08X", (unsigned)rc);
        return -1;
    }
    Vd2DecoderConfig dc;
    memset(&dc, 0, sizeof(dc));
    dc.thisSize = sizeof(dc);
    dc.resourceType = 1, dc.codecType = 1;
    dc.profile = (uint32_t)(p.track.profile ? p.track.profile : 100);
    dc.maxLevel = (uint32_t)(p.track.level > 42 ? p.track.level : 42);
    // The stream's size rounded up to 16, as AvPlayer passes it: with 1920x1088 for a 854x480 clip the decoder laid its pictures out for
    // that size (pitch 896 but the chroma plane not where pitch x height puts it: a garbled picture).
    int sw = p.track.width > 0 ? p.track.width : 1920, sh = p.track.height > 0 ? p.track.height : 1080;
    dc.maxWidth = (sw + 15) & ~15, dc.maxHeight = (sh + 15) & ~15, dc.maxDpbFrames = p.dpbFrames; // AvPlayer passes the stream's value (clamped to 16); -1 = from the level
    dc.pipelineDepth = p.depth, dc.computeQueue = p.queue, dc.cpuAffinity = p.vdecAffinity, dc.cpuPriority = p.vdecPrio, dc.optimizeProgressive = true;
    Vd2DecoderMemory dm;
    memset(&dm, 0, sizeof(dm));
    dm.thisSize = sizeof(dm);
    rc = vd.queryDecoder(&dc, &dm);
    if (rc >= 0)
    {
        dm.cpu = dm.cpuSize ? Direct(p, dm.cpuSize, 0, 0x10000) : nullptr;
        // The decoder's GPU block (DPB + work): AvPlayer in this app gets it from our DPB arena, WB_ONION by default (avplayer_dpb), and
        // plays clean; WC_GARLIC (what Sony asks for, and what 1a4ddba5..6ddbeeea gave it) showed reference corruption. own_gpu_mem=3 for GARLIC.
        dm.gpu = dm.gpuSize ? Direct(p, dm.gpuSize, p.gpuMemType, 0x200000) : nullptr;
        dm.cpuGpu = dm.cpuGpuSize ? Direct(p, dm.cpuGpuSize, 0, 0x10000) : nullptr;
        if ((dm.cpuSize && !dm.cpu) || (dm.gpuSize && !dm.gpu) || (dm.cpuGpuSize && !dm.cpuGpu))
            rc = -1;
    }
    // Output frames from the caller's texture allocator (video.cpp's frames arena: what it checks frames against).
    uint32_t align = dm.frameBufferAlignment > 256 ? dm.frameBufferAlignment : 256;
    p.frameSize = (dm.maxFrameBufferSize + align - 1) & ~(size_t)(align - 1);
    for (int i = 0; i < p.nBuffers && rc >= 0; i++)
    {
        p.frames[i] = (uint8_t *)p.io.allocTexture(p.io.memObject, align, (uint32_t)p.frameSize);
        if (!p.frames[i])
            rc = -1;
    }
    // The ring: each buffer holds the largest sample plus SPS/PPS and start codes, rounded up to 64 KB.
    uint32_t largest = 0;
    for (uint32_t sz : p.track.sizes)
        largest = sz > largest ? sz : largest;
    p.auCap = ((size_t)largest + p.track.sps.size() + p.track.pps.size() + 4096 + 0xFFFF) & ~(size_t)0xFFFF;
    uint8_t *ring = rc >= 0 ? Direct(p, p.auCap * kAuRing, 0, 0x10000) : nullptr;
    for (int i = 0; i < kAuRing && ring; i++)
        p.auRing[i] = ring + p.auCap * i;
    LogFmt(LOG_INFO, "Own player: %d access unit buffers of %zu KB (largest sample %u bytes)", kAuRing, p.auCap >> 10, largest);
    rc = rc >= 0 && ring ? vd.create(&dc, &dm, &p.dec) : -1;
    LogFmt(rc >= 0 ? LOG_INFO : LOG_ERROR, "Own player: Videodec2 decoder (%dx%d, depth %u, DPB %d, GPU memory type %d, queue %d/%d, threads prio %d affinity 0x%llX; cpu %zu KB, gpu %zu KB, cpu+gpu %zu KB, %d frames of %zu KB; "
           "broken pictures %s) -> 0x%08X",
           dc.maxWidth, dc.maxHeight, dc.pipelineDepth, (int)dc.maxDpbFrames, p.gpuMemType, p.vdecPipe, p.vdecQueue, p.vdecPrio, (unsigned long long)p.vdecAffinity, dm.cpuSize >> 10, dm.gpuSize >> 10, dm.cpuGpuSize >> 10, p.nBuffers, p.frameSize >> 10,
           p.dropErrors ? "dropped" : "shown", (unsigned)rc);
    if (rc < 0)
        return -1;
    p.audio = DownloadOptionString("own_audio") != "0" && OpenAudio(p);
    Event(p, 0x02); // ready
    return 0;
}

int Start(void *h)
{
    Player &p = *(Player *)h;
    if (p.running)
        return 0;
    p.running = true;
    if (!StartJoinableThread(p.thread, "own player", [&p]() { DecodeLoop(&p); }, 1024 * 1024))
    {
        p.running = false;
        return -1;
    }
    if (p.audio && !StartJoinableThread(p.audioThread, "own audio", [&p]() { AudioLoop(&p); }, 256 * 1024))
        p.audio = false;
    Event(p, 0x03); // playing
    return 0;
}

int Stop(void *h)
{
    Player &p = *(Player *)h;
    p.running = false;
    JoinThread(p.thread);
    JoinThread(p.audioThread);
    return 0;
}

int Pause(void *h)
{
    ((Player *)h)->paused = true;
    return 0;
}

int Resume(void *h)
{
    ((Player *)h)->paused = false;
    return 0;
}

int Close(void *h)
{
    Player *p = (Player *)h;
    Stop(h);
    if (p->adHandle >= 0)
        ad.destroy(p->adHandle);
    if (p->dec)
        vd.destroy(p->dec);
    if (p->queue)
        vd.releaseQueue(p->queue);
    for (int i = 0; i < p->nBuffers; i++)
        if (p->frames[i] && p->io.freeTexture)
            p->io.freeTexture(p->io.memObject, p->frames[i]);
    FreeAll(*p);
    if (p->fd >= 0)
        close(p->fd);
    LogFmt(LOG_INFO, "Own player: closed (%d pictures, %d flagged as errors)", p->decoded, p->errors);
    delete p;
    return 0;
}

bool GetVideo(void *h, Frame &f)
{
    Player &p = *(Player *)h;
    std::lock_guard<std::mutex> lock(p.lock);
    if (p.out >= 0)
    {
        p.state[p.out] = FB_FREE;
        p.freedAt[p.out] = ++p.releases;
        p.out = -1;
    }
    if (p.paused || p.ready.empty())
        return false;
    // A picture is reported before the decoder's compute work has necessarily written it to memory (a CPU read of the first one saw
    // unwritten memory); our conversion runs on another queue with no order between the two. So a picture goes out only once it has
    // aged (own_age_ms, default 20) or has others behind it (own_behind, default 2), whichever comes first; at the end, when nothing more
    // comes, after the age alone.
    const Ready &front = p.ready.front();
    if (NowUs() - front.outUs < (uint64_t)p.ageUs && (int)p.ready.size() <= p.behind)
        return false;
    Ready r = p.ready.front();
    p.ready.pop_front();
    p.state[r.buffer] = FB_OUT;
    p.out = r.buffer;
    f.data = p.frames[r.buffer];
    f.ptsMs = (uint64_t)r.ptsMs;
    f.width = r.width, f.height = r.height, f.pitch = r.pitch, f.cropRight = r.cropRight, f.cropBottom = r.cropBottom;
    f.fullRange = r.fullRange;
    p.current = f.ptsMs;
    if ((int64_t)f.ptsMs <= p.lastOutPts && p.backwards++ < 5)
        LogFmt(LOG_WARN, "Own player: picture at %llu ms handed out after %lld ms (not in display order)", (unsigned long long)f.ptsMs,
               (long long)p.lastOutPts);
    p.lastOutPts = (int64_t)f.ptsMs;
    return true;
}

bool IsActive(void *h)
{
    Player &p = *(Player *)h;
    return !p.stopSent;
}

uint64_t CurrentTime(void *h)
{
    return ((Player *)h)->current;
}

int Jump(void *h, uint64_t ms)
{
    Player &p = *(Player *)h;
    {
        // Nothing decoded before the jump goes out from now on.
        std::lock_guard<std::mutex> lock(p.lock);
        p.gen++;
        for (const Ready &r : p.ready)
            if (p.state[r.buffer] == FB_READY)
                p.state[r.buffer] = FB_DECODER; // freed by the decode thread's reset, with the rest
        p.ready.clear();
    }
    // own_seek: "near" (default): the nearest sync sample within 2 s of ms on either side, else exact. "exact": the video decodes from the sync sample at or before ms and shows pictures from ms on (the reference
    // pictures on the way cost the catch-up, ~10 ms each: the decoder's real rate); "key": the sync sample at or before ms (instant). The
    // audio starts where the video does.
    int64_t to = (int64_t)ms;
    if (p.seekMode != 0)
    {
        int64_t before = -1, after = -1;
        for (const Sample &sm : p.samples)
            if (sm.sync)
            {
                if (sm.ptsMs <= to)
                    before = sm.ptsMs;
                else if (after < 0)
                    after = sm.ptsMs;
            }
        if (p.seekMode == 1 && before >= 0)
            to = before;
        else if (p.seekMode == 2)
        {
            int64_t best = -1;
            if (before >= 0 && to - before <= 2000)
                best = before;
            if (after >= 0 && after - to <= 2000 && (best < 0 || after - to < to - best))
                best = after;
            if (best >= 0)
                to = best;
        }
    }
    p.seekTo = to;
    p.audioSeek = to;
    return 0;
}

bool StreamInfo(void *h, uint32_t *width, uint32_t *height, uint64_t *durationMs)
{
    Player &p = *(Player *)h;
    *width = (uint32_t)(p.track.width > 0 ? p.track.width : 1920), *height = (uint32_t)(p.track.height > 0 ? p.track.height : 1080);
    *durationMs = p.durationMs;
    return true;
}

bool GetAudio(void *h, Audio &a)
{
    Player &p = *(Player *)h;
    if (!p.audio || p.paused)
        return false;
    std::lock_guard<std::mutex> lock(p.lock);
    if (p.audioQueue.empty())
        return false;
    p.audioOut = std::move(p.audioQueue.front());
    p.audioQueue.pop_front();
    a.pcm = p.audioOut.pcm.data();
    a.frames = p.audioOut.frames;
    a.channels = p.audioOut.channels;
    a.sampleRate = p.audioOut.rate;
    a.ptsMs = p.audioOut.ptsMs;
    return true;
}

bool HasAudio(void *h)
{
    return ((Player *)h)->audio;
}
} // namespace OwnPlayer
