#include "vdec_bench.hpp"
#include "download.hpp"
#include "http.hpp"
#include "log.hpp"
#include "threads.hpp"
#include "util.hpp"
#include "vdec_mp4.hpp"
#include "videodec2_api.hpp"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <string>
#include <vector>
#include <sys/types.h>
#include <orbis/libkernel.h>
#include <orbis/Sysmodule.h>

using namespace vdecmp4;

namespace
{
// ---- our own view of the decoder APIs (layouts of the public structures, observed on the console's firmware) ----
struct Vd1Config
{
    size_t thisSize;
    uint32_t codecType; // 0 = AVC
    uint32_t profile, maxLevel;
    int32_t maxWidth, maxHeight, maxDpbFrames;
    uint64_t flags;
};
struct Vd1Resource
{
    size_t thisSize;
    size_t cpuSize;
    void *cpu;
    size_t cpuGpuSize;
    void *cpuGpu;
    size_t maxFrameBufferSize;
    uint32_t frameBufferAlignment;
};
struct Vd1Ctrl
{
    size_t thisSize;
    uintptr_t handle;
    uint64_t version;
};
struct Vd1FrameBuffer
{
    size_t thisSize;
    void *frameBuffer;
    size_t frameBufferSize;
};
struct Vd1Picture
{
    size_t thisSize;
    uint32_t isValid, codecType, width, pitch, height, isError;
    uint64_t pts, attached;
    uint8_t codec[64];
};
static_assert(sizeof(Vd1Config) == 40 && sizeof(Vd1Resource) == 56 && sizeof(Vd1Picture) == 112, "Videodec structure sizes");

struct Api
{
    int (*v2QueryCompute)(Vd2ComputeMemory *);
    int (*v2AllocQueue)(const Vd2ComputeConfig *, const Vd2ComputeMemory *, void **);
    int (*v2ReleaseQueue)(void *);
    int (*v2QueryDecoder)(const Vd2DecoderConfig *, Vd2DecoderMemory *);
    int (*v2Create)(const Vd2DecoderConfig *, const Vd2DecoderMemory *, void **);
    int (*v2Delete)(void *);
    int (*v2Decode)(void *, const VdInput *, Vd2FrameBuffer *, Vd2Output *);
    int (*v2Flush)(void *, Vd2FrameBuffer *, Vd2Output *);
    int (*v2PictureInfo)(const Vd2Output *, void *first, void *second);
    int (*v1Query)(const Vd1Config *, Vd1Resource *);
    int (*v1Create)(const Vd1Config *, const Vd1Resource *, Vd1Ctrl *);
    int (*v1Delete)(Vd1Ctrl *);
    int (*v1Decode)(Vd1Ctrl *, const VdInput *, Vd1FrameBuffer *, Vd1Picture *);
    int (*v1Flush)(Vd1Ctrl *, Vd1FrameBuffer *, Vd1Picture *);
} api;

typedef int (*AllocDirectFn)(off_t, off_t, size_t, size_t, int, off_t *);
typedef int (*MapDirectFn)(void **, size_t, int, int, off_t, size_t);

// Direct memory, CPU+GPU read/write: type 0 WB_ONION, 3 WC_GARLIC. Recorded in *list so a run gives it all back (FreeAll).
struct Block
{
    void *addr;
    size_t size;
    off_t phys;
};

uint8_t *Direct(std::vector<Block> &list, size_t size, int type, size_t align)
{
    size = (size + 0x3FFF) & ~(size_t)0x3FFF;
    off_t phys = 0;
    void *addr = nullptr;
    int rc = ((AllocDirectFn)(void *)sceKernelAllocateDirectMemory)(0, (off_t)sceKernelGetDirectMemorySize(), size, align, type, &phys);
    if (rc == 0)
        rc = ((MapDirectFn)(void *)sceKernelMapDirectMemory)(&addr, size, 0x33, 0, phys, align);
    if (rc != 0)
    {
        LogFmt(LOG_WARN, "Vdec bench: %zu KB of direct memory type %d: 0x%08X", size >> 10, type, (unsigned)rc);
        if (phys && !addr)
            sceKernelReleaseDirectMemory(phys, size);
        return nullptr;
    }
    list.push_back({addr, size, phys});
    return (uint8_t *)addr;
}

void FreeAll(std::vector<Block> &list)
{
    for (Block &b : list)
    {
        sceKernelMunmap(b.addr, b.size);
        sceKernelReleaseDirectMemory(b.phys, b.size);
    }
    list.clear();
}

uint64_t NowUs()
{
    return sceKernelGetProcessTime();
}

struct Job
{
    const Track *track;
    const std::vector<uint8_t> *file;
    const std::vector<Sample> *samples;
    int lib, index, depth;
    uint64_t affinity = 0; // vdec_bench_affinity (hex), 0 = inherited
    int prio = -1;         // vdec_bench_prio, -1 = inherited
    // results
    int out = 0, errors = 0, decodeCalls = 0;
    uint64_t us = 0, decodeUs = 0, decodeMax = 0;
    std::string why;
    std::vector<Block> mem;
    int rcSeen[4] = {0, 0, 0, 0}; // the first distinct non-zero return codes of Decode
};

// A frame the decoder flags isErrorFrame: which sample it was (the attached data we passed), IDR or not, its size; the first 12 logged, the
// rest counted. SceVideodec2AvcPictureInfo is 104 bytes: isValid @8, attachedData @32, idrPictureflag @40.
void NoteErrorFrame(Job &j, const Vd2Output &o, size_t fed)
{
    j.errors++;
    if (j.errors > 12)
        return;
    uint8_t pic[2][104];
    memset(pic, 0, sizeof(pic));
    uint64_t size = 104;
    memcpy(pic[0], &size, 8);
    memcpy(pic[1], &size, 8);
    int rc = api.v2PictureInfo ? api.v2PictureInfo(&o, pic[0], pic[1]) : -1;
    uint64_t attached = 0;
    memcpy(&attached, pic[0] + 32, 8);
    LogFmt(LOG_INFO, "Vdec bench: [%d] error frame #%d (after feeding sample %zu): %ux%u pitch %u, pictures %u; picture info 0x%08X: valid %u, sample %llu, idr %u",
           j.index, j.errors, fed, o.width, o.height, o.pitch, o.pictureCount, (unsigned)rc, pic[0][8], (unsigned long long)attached, pic[0][40]);
}

// Is the output linear NV12? The BioShock trailer's first frame decoded by ffmpeg (host), luma at 25 points (x 100/500/960/1400/1800 for
// y 100/300/540/800/1000) and its mean: read the output as linear rows pitch bytes apart and compare. A tiled output reads as noise here.
void LayoutCheck(const Vd2Output &o)
{
    static const uint8_t kRef[25] = {33, 17, 158, 20, 18, 168, 19, 17, 112, 78, 17, 173, 19, 95, 85, 153, 141, 17, 33, 76, 17, 100, 56, 17, 17};
    static const int kX[5] = {100, 500, 960, 1400, 1800}, kY[5] = {100, 300, 540, 800, 1000};
    if (!o.frameBuffer || o.pitch < 1920 || o.height < 1080)
        return;
    const volatile uint8_t *yp = (const volatile uint8_t *)o.frameBuffer;
    int close = 0, worst = 0;
    char got[160];
    int n = 0;
    for (int k = 0; k < 25; k++)
    {
        int v = yp[(size_t)kY[k / 5] * o.pitch + kX[k % 5]], d = abs(v - kRef[k]);
        close += d <= 3;
        worst = d > worst ? d : worst;
        n += snprintf(got + n, sizeof(got) - n, "%d ", v);
    }
    uint64_t sum = 0;
    for (int y = 0; y < 1080; y += 4)
        for (int x = 0; x < 1920; x += 4)
            sum += yp[(size_t)y * o.pitch + x];
    LogFmt(LOG_INFO, "Vdec bench: layout check of the first frame as linear NV12 (pitch %u): %d of 25 luma points within 3 of ffmpeg's (worst %d), "
                     "mean luma %.1f (ffmpeg 68.9); read %s",
           o.pitch, close, worst, sum / (270.0 * 480.0), got);
}

void NoteRc(Job &j, int rc)
{
    if (rc == 0)
        return;
    for (int k = 0; k < 4; k++)
    {
        if (j.rcSeen[k] == rc)
            return;
        if (j.rcSeen[k] == 0)
        {
            j.rcSeen[k] = rc;
            LogFmt(LOG_INFO, "Vdec bench: [%d] decode returned 0x%08X (first time, call %d)", j.index, (unsigned)rc, j.decodeCalls);
            return;
        }
    }
}

const int kFrameBuffers = 16; // more than the pipeline holds, so no buffer is reused while the decoder still writes it

void RunVd2(Job &j)
{
    Vd2ComputeMemory cm;
    memset(&cm, 0, sizeof(cm));
    cm.thisSize = sizeof(cm);
    LogFmt(LOG_INFO, "Vdec bench: [%d] sceVideodec2QueryComputeMemoryInfo...", j.index);
    int rc = api.v2QueryCompute(&cm);
    LogFmt(LOG_INFO, "Vdec bench: [%d] ... -> 0x%08X, %zu KB", j.index, (unsigned)rc, cm.cpuGpuSize >> 10);
    if (rc < 0)
    {
        j.why = "sceVideodec2QueryComputeMemoryInfo " + std::to_string(rc);
        return;
    }
    cm.cpuGpu = Direct(j.mem, cm.cpuGpuSize, 0, 0x10000);
    Vd2ComputeConfig cc;
    memset(&cc, 0, sizeof(cc));
    cc.thisSize = sizeof(cc);
    cc.pipe = (uint16_t)(1 + j.index), cc.queue = 5; // away from AvPlayer's 0/0 and our trailer queue (6/7)
    void *queue = nullptr;
    rc = cm.cpuGpu ? api.v2AllocQueue(&cc, &cm, &queue) : -1;
    LogFmt(rc >= 0 ? LOG_INFO : LOG_WARN, "Vdec bench: [%d] Videodec2 compute queue (pipe %d queue %d, %zu KB) -> 0x%08X", j.index, cc.pipe, cc.queue,
           cm.cpuGpuSize >> 10, (unsigned)rc);
    if (rc < 0)
    {
        j.why = "compute queue";
        return;
    }
    Vd2DecoderConfig dc;
    memset(&dc, 0, sizeof(dc));
    dc.thisSize = sizeof(dc);
    dc.resourceType = 1, dc.codecType = 1, dc.profile = (uint32_t)(j.track->profile ? j.track->profile : 100), dc.maxLevel = 42;
    dc.maxWidth = 1920, dc.maxHeight = 1088, dc.maxDpbFrames = -1;
    dc.pipelineDepth = (uint32_t)j.depth, dc.computeQueue = queue, dc.cpuAffinity = j.affinity, dc.cpuPriority = j.prio;
    dc.optimizeProgressive = true;
    Vd2DecoderMemory dm;
    memset(&dm, 0, sizeof(dm));
    dm.thisSize = sizeof(dm);
    rc = api.v2QueryDecoder(&dc, &dm);
    LogFmt(rc >= 0 ? LOG_INFO : LOG_WARN, "Vdec bench: [%d] Videodec2 memory: cpu %zu KB, gpu %zu KB, cpu+gpu %zu KB, frame %zu KB (align %u) -> 0x%08X",
           j.index, dm.cpuSize >> 10, dm.gpuSize >> 10, dm.cpuGpuSize >> 10, dm.maxFrameBufferSize >> 10, dm.frameBufferAlignment, (unsigned)rc);
    if (rc < 0)
    {
        j.why = "sceVideodec2QueryDecoderMemoryInfo";
        api.v2ReleaseQueue(queue);
        return;
    }
    dm.cpu = dm.cpuSize ? Direct(j.mem, dm.cpuSize, 0, 0x10000) : nullptr;
    dm.gpu = dm.gpuSize ? Direct(j.mem, dm.gpuSize, 3, 0x200000) : nullptr;
    dm.cpuGpu = dm.cpuGpuSize ? Direct(j.mem, dm.cpuGpuSize, 0, 0x10000) : nullptr;
    size_t align = dm.frameBufferAlignment > 0x10000 ? dm.frameBufferAlignment : 0x10000;
    size_t fbSize = (dm.maxFrameBufferSize + align - 1) & ~(align - 1);
    uint8_t *fbs = Direct(j.mem, fbSize * kFrameBuffers, 3, align > 0x200000 ? align : 0x200000);
    void *dec = nullptr;
    rc = (dm.cpuSize && !dm.cpu) || (dm.gpuSize && !dm.gpu) || (dm.cpuGpuSize && !dm.cpuGpu) || !fbs ? -1 : api.v2Create(&dc, &dm, &dec);
    LogFmt(rc >= 0 ? LOG_INFO : LOG_WARN, "Vdec bench: [%d] sceVideodec2CreateDecoder (depth %u) -> 0x%08X", j.index, dc.pipelineDepth, (unsigned)rc);
    if (rc < 0)
    {
        j.why = "sceVideodec2CreateDecoder";
        api.v2ReleaseQueue(queue);
        return;
    }
    // A ring of access unit buffers: the decoder reads one after Decode returned (one buffer for all gave garbage input and a fake 187-253
    // fps in 6dc63910..dadc5cd6).
    const int kRing = 16;
    const size_t kCap = 2 << 20;
    uint8_t *ring = Direct(j.mem, kCap * kRing, 0, 0x10000);
    int fb = 0;
    uint64_t t0 = NowUs();
    for (size_t i = 0; i < j.samples->size() && ring; i++)
    {
        uint8_t *au = ring + kCap * (i % kRing);
        VdInput in;
        memset(&in, 0, sizeof(in));
        in.thisSize = sizeof(in);
        in.au = au;
        in.auSize = AnnexB(*j.track, j.file->data(), (*j.samples)[i], au, kCap);
        in.pts = in.dts = ~0ull;
        in.attached = i;
        Vd2FrameBuffer f;
        memset(&f, 0, sizeof(f));
        f.thisSize = sizeof(f);
        f.frameBuffer = fbs + fbSize * fb;
        f.frameBufferSize = fbSize;
        Vd2Output o;
        memset(&o, 0, sizeof(o));
        o.thisSize = sizeof(o);
        uint64_t d0 = NowUs();
        rc = api.v2Decode(dec, &in, &f, &o);
        uint64_t d = NowUs() - d0;
        j.decodeCalls++, j.decodeUs += d, j.decodeMax = d > j.decodeMax ? d : j.decodeMax;
        NoteRc(j, rc);
        if (f.isAccepted)
            fb = (fb + 1) % kFrameBuffers;
        if (o.isValid)
        {
            if (j.out == 0)
            {
                LogFmt(LOG_INFO, "Vdec bench: [%d] first frame: %ux%u pitch %u, %zu bytes at %p, error %d (after feeding sample %zu)", j.index, o.width, o.height,
                       o.pitch, o.frameBufferSize, o.frameBuffer, o.isError ? 1 : 0, i);
                if (j.index == 0)
                    LayoutCheck(o);
            }
            j.out++;
            if (o.isError)
                NoteErrorFrame(j, o, i);
        }
        if (rc < 0 && j.errors++ > 20)
            break;
    }
    for (int k = 0; k < 32; k++)
    {
        Vd2FrameBuffer f;
        memset(&f, 0, sizeof(f));
        f.thisSize = sizeof(f);
        f.frameBuffer = fbs + fbSize * fb;
        f.frameBufferSize = fbSize;
        Vd2Output o;
        memset(&o, 0, sizeof(o));
        o.thisSize = sizeof(o);
        rc = api.v2Flush(dec, &f, &o);
        if (f.isAccepted)
            fb = (fb + 1) % kFrameBuffers;
        if (!o.isValid)
            break;
        j.out++;
    }
    j.us = NowUs() - t0;
    api.v2Delete(dec);
    api.v2ReleaseQueue(queue);
    FreeAll(j.mem);
}

void RunVd1(Job &j)
{
    Vd1Config c;
    memset(&c, 0, sizeof(c));
    c.thisSize = sizeof(c);
    c.codecType = 0, c.profile = (uint32_t)(j.track->profile ? j.track->profile : 100), c.maxLevel = 42;
    c.maxWidth = 1920, c.maxHeight = 1088, c.maxDpbFrames = -1;
    Vd1Resource r;
    memset(&r, 0, sizeof(r));
    r.thisSize = sizeof(r);
    int rc = api.v1Query(&c, &r);
    LogFmt(rc >= 0 ? LOG_INFO : LOG_WARN, "Vdec bench: [%d] Videodec memory: cpu %zu KB, cpu+gpu %zu KB, frame %zu KB (align %u) -> 0x%08X", j.index,
           r.cpuSize >> 10, r.cpuGpuSize >> 10, r.maxFrameBufferSize >> 10, r.frameBufferAlignment, (unsigned)rc);
    if (rc < 0)
    {
        j.why = "sceVideodecQueryResourceInfo";
        return;
    }
    r.cpu = r.cpuSize ? Direct(j.mem, r.cpuSize, 0, 0x10000) : nullptr;
    r.cpuGpu = r.cpuGpuSize ? Direct(j.mem, r.cpuGpuSize, 0, 0x200000) : nullptr;
    size_t align = r.frameBufferAlignment > 0x10000 ? r.frameBufferAlignment : 0x10000;
    size_t fbSize = (r.maxFrameBufferSize + align - 1) & ~(align - 1);
    uint8_t *fbs = Direct(j.mem, fbSize * kFrameBuffers, 3, align > 0x200000 ? align : 0x200000);
    Vd1Ctrl ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.thisSize = sizeof(ctrl);
    rc = (r.cpuSize && !r.cpu) || (r.cpuGpuSize && !r.cpuGpu) || !fbs ? -1 : api.v1Create(&c, &r, &ctrl);
    LogFmt(rc >= 0 ? LOG_INFO : LOG_WARN, "Vdec bench: [%d] sceVideodecCreateDecoder -> 0x%08X", j.index, (unsigned)rc);
    if (rc < 0)
    {
        j.why = "sceVideodecCreateDecoder";
        return;
    }
    // A ring of access unit buffers: the decoder reads one after Decode returned (one buffer for all gave garbage input and a fake 187-253
    // fps in 6dc63910..dadc5cd6).
    const int kRing = 16;
    const size_t kCap = 2 << 20;
    uint8_t *ring = Direct(j.mem, kCap * kRing, 0, 0x10000);
    int fb = 0;
    uint64_t t0 = NowUs();
    for (size_t i = 0; i < j.samples->size() && ring; i++)
    {
        uint8_t *au = ring + kCap * (i % kRing);
        VdInput in;
        memset(&in, 0, sizeof(in));
        in.thisSize = sizeof(in);
        in.au = au;
        in.auSize = AnnexB(*j.track, j.file->data(), (*j.samples)[i], au, kCap);
        in.pts = in.dts = ~0ull;
        in.attached = i;
        Vd1FrameBuffer f;
        memset(&f, 0, sizeof(f));
        f.thisSize = sizeof(f);
        f.frameBuffer = fbs + fbSize * fb;
        f.frameBufferSize = fbSize;
        Vd1Picture p;
        memset(&p, 0, sizeof(p));
        p.thisSize = sizeof(p);
        uint64_t d0 = NowUs();
        rc = api.v1Decode(&ctrl, &in, &f, &p);
        uint64_t d = NowUs() - d0;
        j.decodeCalls++, j.decodeUs += d, j.decodeMax = d > j.decodeMax ? d : j.decodeMax;
        NoteRc(j, rc);
        fb = (fb + 1) % kFrameBuffers;
        if (p.isValid)
            j.out++, j.errors += p.isError ? 1 : 0;
        if (rc < 0 && j.errors++ > 20)
            break;
    }
    for (int k = 0; k < 32; k++)
    {
        Vd1FrameBuffer f;
        memset(&f, 0, sizeof(f));
        f.thisSize = sizeof(f);
        f.frameBuffer = fbs + fbSize * fb;
        f.frameBufferSize = fbSize;
        Vd1Picture p;
        memset(&p, 0, sizeof(p));
        p.thisSize = sizeof(p);
        rc = api.v1Flush(&ctrl, &f, &p);
        if (!p.isValid)
            break;
        j.out++;
        fb = (fb + 1) % kFrameBuffers;
    }
    j.us = NowUs() - t0;
    api.v1Delete(&ctrl);
    FreeAll(j.mem);
}

template <typename T> bool Sym(int handle, const char *name, T &fn)
{
    void *addr = nullptr;
    if (handle < 0 || sceKernelDlsym(handle, name, &addr) != 0 || !addr)
    {
        LogFmt(LOG_WARN, "Vdec bench: %s missing", name);
        fn = nullptr;
        return false;
    }
    fn = (T)addr;
    return true;
}

void Bench()
{
    int which = atoi(DownloadOptionString("vdec_bench").c_str());
    int inst = atoi(DownloadOptionString("vdec_bench_inst").c_str()), depth = atoi(DownloadOptionString("vdec_bench_depth").c_str()),
        mb = atoi(DownloadOptionString("vdec_bench_mb").c_str());
    std::string url = DownloadOptionString("vdec_bench_url");
    if (url.empty())
    {
        LogFmt(LOG_WARN, "Vdec bench: set vdec_bench_url to an MP4 (H.264) to measure");
        return;
    }
    inst = inst < 1 ? 1 : inst > 3 ? 3 : inst;
    depth = depth < 1 || depth > 8 ? 6 : depth;
    mb = mb < 2 || mb > 48 ? 12 : mb;
    SleepMs(8000); // the network and the UI first
    std::string body;
    HttpOptions o;
    o.timeoutSec = 120;
    o.maxBytes = (size_t)mb << 20;
    o.headers.push_back("Range: bytes=0-" + std::to_string(((uint64_t)mb << 20) - 1));
    uint64_t t0 = NowUs();
    long code = 0;
    bool ok = false;
    for (int attempt = 0; attempt < 5 && !ok; attempt++)
    {
        if (attempt)
            SleepMs(3000);
        body.clear();
        ok = HttpFetch(url, body, o, &code);
    }
    LogFmt(ok ? LOG_INFO : LOG_WARN, "Vdec bench: fetched %zu KB of %s in %llu ms (HTTP %ld)", body.size() >> 10, url.c_str(),
           (unsigned long long)(NowUs() - t0) / 1000, code);
    if (!ok)
        return;
    std::vector<uint8_t> file(body.begin(), body.end());
    std::string().swap(body);
    Track none;
    std::vector<Track> tracks;
    Walk(file.data(), file.data() + file.size(), none, tracks);
    if (tracks.empty() || tracks[0].sps.empty() || tracks[0].pps.empty())
    {
        LogFmt(LOG_WARN, "Vdec bench: no H.264 track with an avcC in the first %d MB (moov at the end?)", mb);
        return;
    }
    const Track &t = tracks[0];
    std::vector<Sample> samples = Samples(t, file.size());
    int syncs = 0;
    for (const Sample &s : samples)
        syncs += s.sync ? 1 : 0;
    LogFmt(LOG_INFO, "Vdec bench: H.264 profile %d level %d, NAL length %d, SPS %zu B, PPS %zu B; %zu of %zu samples in the fetched part (%d sync)",
           t.profile, t.level, t.lengthSize, t.sps.size(), t.pps.size(), samples.size(), t.sizes.size(), syncs);
    if (samples.size() < 30)
        return;

    for (int lib = 1; lib <= 2; lib++)
    {
        if (!(which == 3 || which == lib))
            continue;
        const char *path = lib == 1 ? "/system/common/lib/libSceVideodec2.sprx" : "/system/common/lib/libSceVideodec.sprx";
        // Through the system module loader first, as AvPlayer does (it brings libSceVdecCore & co. up): the bench crashed in its first call
        // when the module was only loaded with sceKernelLoadStartModule before any trailer had played (6dc63910 ran after one).
        int sm = sceSysmoduleLoadModule(lib == 1 ? ORBIS_SYSMODULE_VIDEODEC2 : ORBIS_SYSMODULE_VIDEODEC);
        LogFmt(LOG_INFO, "Vdec bench: sysmodule %s -> 0x%08X", lib == 1 ? "VIDEODEC2" : "VIDEODEC", (unsigned)sm);
        int h = (int)sceKernelLoadStartModule(path, 0, nullptr, 0, nullptr, nullptr);
        LogFmt(h >= 0 ? LOG_INFO : LOG_WARN, "Vdec bench: %s -> 0x%08X", path, (unsigned)h);
        bool have = h >= 0;
        if (lib == 1)
            have = have && Sym(h, "sceVideodec2QueryComputeMemoryInfo", api.v2QueryCompute) && Sym(h, "sceVideodec2AllocateComputeQueue", api.v2AllocQueue) &&
                   Sym(h, "sceVideodec2ReleaseComputeQueue", api.v2ReleaseQueue) && Sym(h, "sceVideodec2QueryDecoderMemoryInfo", api.v2QueryDecoder) &&
                   Sym(h, "sceVideodec2CreateDecoder", api.v2Create) && Sym(h, "sceVideodec2DeleteDecoder", api.v2Delete) &&
                   Sym(h, "sceVideodec2Decode", api.v2Decode) && Sym(h, "sceVideodec2Flush", api.v2Flush);
        if (lib == 1 && have)
            Sym(h, "sceVideodec2GetPictureInfo", api.v2PictureInfo);
        else
            have = have && Sym(h, "sceVideodecQueryResourceInfo", api.v1Query) && Sym(h, "sceVideodecCreateDecoder", api.v1Create) &&
                   Sym(h, "sceVideodecDeleteDecoder", api.v1Delete) && Sym(h, "sceVideodecDecode", api.v1Decode) &&
                   Sym(h, "sceVideodecFlush", api.v1Flush);
        if (!have)
            continue;
        std::vector<Job> jobs(inst);
        std::vector<ThreadHandle> threads(inst);
        uint64_t w0 = NowUs();
        for (int i = 0; i < inst; i++)
        {
            jobs[i].track = &t, jobs[i].file = &file, jobs[i].samples = &samples, jobs[i].lib = lib, jobs[i].index = i, jobs[i].depth = depth;
            std::string ba = DownloadOptionString("vdec_bench_affinity"), bp = DownloadOptionString("vdec_bench_prio");
            jobs[i].affinity = ba.empty() ? 0 : strtoull(ba.c_str(), nullptr, 16);
            jobs[i].prio = bp.empty() ? -1 : atoi(bp.c_str());
            Job *jp = &jobs[i];
            if (!StartJoinableThread(threads[i], "vdec bench", [jp]() { jp->lib == 1 ? RunVd2(*jp) : RunVd1(*jp); }))
                jobs[i].why = "no thread";
        }
        for (int i = 0; i < inst; i++)
        {
            JoinThread(threads[i]);
            FreeAll(jobs[i].mem); // what a failed run left (a finished one gave it back)
        }
        uint64_t wall = NowUs() - w0;
        int total = 0;
        for (Job &j : jobs)
        {
            total += j.out;
            LogFmt(j.why.empty() ? LOG_INFO : LOG_WARN,
                   "Vdec bench: %s [%d]: %d frames out of %zu samples in %.2f s = %.1f fps; decode call avg %.2f ms, max %.2f ms (%d calls), %d errors%s%s",
                   lib == 1 ? "Videodec2" : "Videodec", j.index, j.out, samples.size(), j.us / 1e6, j.us ? j.out * 1e6 / j.us : 0.0,
                   j.decodeCalls ? j.decodeUs / 1000.0 / j.decodeCalls : 0.0, j.decodeMax / 1000.0, j.decodeCalls, j.errors,
                   j.why.empty() ? "" : "; stopped at ", j.why.c_str());
        }
        LogFmt(LOG_INFO, "Vdec bench: %s, %d instance(s), depth %d: %d frames in %.2f s = %.1f fps in total", lib == 1 ? "Videodec2" : "Videodec", inst,
               depth, total, wall / 1e6, wall ? total * 1e6 / wall : 0.0);
    }
    LogFmt(LOG_INFO, "Vdec bench: done");
}
} // namespace

void VdecBenchStart()
{
    if (atoi(DownloadOptionString("vdec_bench").c_str()) <= 0)
        return;
    LogFmt(LOG_INFO, "Vdec bench: starting in 8 s");
    StartThread("vdec bench", Bench, 1024 * 1024);
}
