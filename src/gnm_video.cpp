#include "gnm_video.hpp"
#include "download.hpp"
#include "gnm_pm4.hpp"
#include "gpu.hpp"
#include "log.hpp"
#include "render.hpp"
#include "vdec_bench.hpp"
#include "yuv.hpp"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <algorithm>
#include <sys/types.h>
#include <unistd.h>
#include <emmintrin.h>
#include <orbis/libkernel.h>

namespace
{
#include "gnm_shaders.inc"

typedef int (*AllocDirectFn)(off_t, off_t, size_t, size_t, int, off_t *);
typedef int (*MapDirectFn)(void **, size_t, int, int, off_t, size_t);

// GnmDriver entry points (prototypes as in OpenOrbis' GnmDriver.h; argument use checked in the module on the console's firmware).
typedef int (*SubmitFn)(uint32_t count, void *dcb[], uint32_t *dcbBytes, void *ccb[], uint32_t *ccbBytes);
typedef int (*SubmitDoneFn)();
typedef int (*AreSubmitsAllowedFn)();
typedef int (*SetCsFn)(uint32_t *cmd, uint32_t numDw, const void *regs, uint32_t modifier); // >= 25 dwords; regs[1] must be 0
typedef int (*DispatchFn)(uint32_t *cmd, uint32_t numDw, uint32_t x, uint32_t y, uint32_t z, uint32_t flags); // exactly 9 dwords
typedef int (*DispatchInitFn)(uint32_t *cmd, uint32_t numDw); // compute default state, 256 dwords, returns 256
// Our own compute queue: pipe < 7, queue < 8, ring 256-byte aligned, a power of two in dwords, read pointer 4-byte aligned; returns the
// virtual queue id (pipe * 8 + queue + 1) or a negative error (checked in the module at 0x3cf0). DingDong writes the doorbell.
typedef int (*MapCqFn)(uint32_t pipe, uint32_t queue, void *ring, uint32_t ringDw, void *readPtr);
typedef int (*MapCqPrioFn)(uint32_t pipe, uint32_t queue, void *ring, uint32_t ringDw, void *readPtr, uint32_t pipePriority);
typedef void (*DingDongFn)(uint32_t vqueue, uint32_t nextOffsetDw);

struct Gnm
{
    SubmitFn submit;
    SubmitDoneFn submitDone;
    AreSubmitsAllowedFn areSubmitsAllowed;
    SetCsFn setCs;
    DispatchFn dispatch;
    DispatchInitFn dispatchInit;
    MapCqFn mapCq;
    MapCqPrioFn mapCqPrio;
    DingDongFn dingDong;
} g;

// Memory: control (command buffers, labels, shader code, the compute queue's ring) in WB_ONION, coherent with the CPU's caches; the
// trailer's RGBA targets in WC_GARLIC (GnmVideoInit). Mapped CPU+GPU read/write, never released.
const size_t kCtlSize = 0x100000;
const uint32_t kDcbDwords = 0x10000 / 4;          // control + 0: the command buffer (64 KB)
const size_t kLabelOff = 0x10000;                 // control + 64 KB: one 64-byte label block per step
const size_t kVideoDcbOff = 0x20000;              // the trailer's command buffers, one per ring slot (64 KB each)
const size_t kVideoRingOff = 0x60000, kVideoRingDw = 0x4000; // our compute queue's ring (64 KB)
const size_t kVideoReadPtrOff = 0x10F00;                      // and where the GPU reports its read offset
const size_t kVideoCsOff = 0x14000, kVideoCbOff = 0x15000; // the compute shader's code (256-byte aligned), its constant buffers (256 bytes a slot)
const int kVideoLabelStep = 16;                   // and their label blocks (Label(16 + slot); the test uses step 0)

uint8_t *s_ctl = nullptr;

uint8_t *MapDirect(size_t size, int type, const char *what, size_t align = 0x10000)
{
    off_t phys = 0;
    void *addr = nullptr;
    int rc = ((AllocDirectFn)(void *)sceKernelAllocateDirectMemory)(0, (off_t)sceKernelGetDirectMemorySize(), size, align, type, &phys);
    if (rc == 0)
    {
        rc = ((MapDirectFn)(void *)sceKernelMapDirectMemory)(&addr, size, 0x33 /* CPU+GPU rw */, 0, phys, align);
        if (rc != 0)
            sceKernelReleaseDirectMemory(phys, size);
    }
    LogFmt(rc == 0 ? LOG_INFO : LOG_WARN, "GNM test: %s memory (type %d, %u KB): 0x%08X at %p", what, type, (unsigned)(size >> 10), (unsigned)rc,
           addr);
    return rc == 0 ? (uint8_t *)addr : nullptr;
}

uint64_t Addr(const void *p)
{
    return (uint64_t)(uintptr_t)p;
}

uint64_t NowUs()
{
    return sceKernelGetProcessTime();
}

bool MapMemory()
{
    if (!s_ctl)
        s_ctl = MapDirect(kCtlSize, 0 /* WB_ONION */, "control");
    return s_ctl && !(Addr(s_ctl) >> 40);
}

// The GPU's end-of-pipe writes go to memory: the CPU's copy of a label's line is flushed before reading it, in case the write didn't
// snoop it out of the cache (a stale line would read "not done" for ever).
void FreshLine(volatile uint32_t *l)
{
    _mm_clflush((const void *)l);
    _mm_mfence();
}

// Label block of a step: [0] 0xC0FFEE (WRITE_DATA), [2..3] GPU clock at the start, [4..5] at the end (both EOP, 100 MHz).
volatile uint32_t *Label(int step)
{
    return (volatile uint32_t *)(s_ctl + kLabelOff + step * 64);
}

void BeginStep(Pm4 &c, int step)
{
    volatile uint32_t *l = Label(step);
    for (int i = 0; i < 16; i++)
        l[i] = 0;
    Pm4EndOfPipe(c, Addr((const void *)(l + 2)), EOP_DATA_GLOBAL_CLOCK, 0);
    uint32_t v = 0xC0FFEE;
    Pm4WriteData(c, Addr((const void *)l), &v, 1);
}

// Ends the command buffer with the closing timestamp, submits it and waits for it. False (logged) if anything failed or it never finished.
bool SubmitStep(Pm4 &c, int step, const char *what)
{
    volatile uint32_t *l = Label(step);
    Pm4EndOfPipe(c, Addr((const void *)(l + 4)), EOP_DATA_GLOBAL_CLOCK, 0);
    uint32_t bad = 0;
    int packets = Pm4Walk(c.buf, c.n, &bad);
    if (c.overflow || packets < 0)
    {
        LogFmt(LOG_WARN, "GNM test: %s: command buffer %s (%u dwords; dword %u is 0x%08X): not submitted", what, c.overflow ? "overflowed" : "malformed",
               c.n, bad, bad < c.n ? c.buf[bad] : 0);
        return false;
    }
    _mm_sfence();
    void *dcb[1] = {c.buf};
    uint32_t bytes[1] = {c.n * 4};
    int allowed = g.areSubmitsAllowed ? g.areSubmitsAllowed() : -1;
    uint64_t t0 = NowUs();
    int rc = g.submit(1, dcb, bytes, nullptr, nullptr);
    int rcDone = g.submitDone();
    uint64_t tSubmitted = NowUs();
    LogFmt(LOG_INFO, "GNM test: %s: %u dwords, %d packets; submits allowed %d; sceGnmSubmitCommandBuffers 0x%08X, sceGnmSubmitDone 0x%08X (%llu us)",
           what, c.n, packets, allowed, (unsigned)rc, (unsigned)rcDone, (unsigned long long)(tSubmitted - t0));
    if (rc != 0)
        return false;
    uint64_t deadline = t0 + 500000;
    while (FreshLine(l), l[4] == 0 && l[5] == 0 && NowUs() < deadline)
        usleep(200);
    uint64_t tSeen = NowUs();
    uint64_t gpu0 = l[2] | (uint64_t)l[3] << 32, gpu1 = l[4] | (uint64_t)l[5] << 32;
    bool done = gpu1 != 0;
    LogFmt(done ? LOG_INFO : LOG_WARN, "GNM test: %s: %s after %llu us (CPU); label 0x%08X (want 00C0FFEE); GPU clock %llu -> %llu = %.1f us on the GPU",
           what, done ? "done" : "NOT done", (unsigned long long)(tSeen - t0), l[0], (unsigned long long)gpu0, (unsigned long long)gpu1,
           done && gpu0 && gpu1 >= gpu0 ? (gpu1 - gpu0) / 100.0 : -1.0);
    return done && l[0] == 0xC0FFEE;
}

bool LoadDriver()
{
    static int s_loaded = 0; // 1 ok, -1 failed
    if (s_loaded)
        return s_loaded > 0;
    s_loaded = -1;
    int startRet = 0;
    int handle = (int)sceKernelLoadStartModule("/system/common/lib/libSceGnmDriver.sprx", 0, nullptr, 0, nullptr, &startRet);
    LogFmt(handle >= 0 ? LOG_INFO : LOG_WARN, "GNM test: libSceGnmDriver.sprx -> 0x%08X (start 0x%08X)", (unsigned)handle, (unsigned)startRet);
    if (handle < 0)
        return false;
    struct
    {
        const char *name;
        void **fn;
        bool needed;
    } syms[] = {
        {"sceGnmSubmitCommandBuffers", (void **)&g.submit, true},
        {"sceGnmSubmitDone", (void **)&g.submitDone, true},
        {"sceGnmAreSubmitsAllowed", (void **)&g.areSubmitsAllowed, false},
        {"sceGnmSetCsShaderWithModifier", (void **)&g.setCs, false},
        {"sceGnmDispatchDirect", (void **)&g.dispatch, false},
        {"sceGnmDispatchInitDefaultHardwareState", (void **)&g.dispatchInit, false},
        {"sceGnmMapComputeQueue", (void **)&g.mapCq, false},
        {"sceGnmMapComputeQueueWithPriority", (void **)&g.mapCqPrio, false},
        {"sceGnmDingDong", (void **)&g.dingDong, false},
    };
    bool ok = true;
    std::string missing;
    for (auto &s : syms)
    {
        void *addr = nullptr;
        if (sceKernelDlsym(handle, s.name, &addr) != 0 || !addr)
        {
            addr = nullptr;
            missing += std::string(" ") + s.name;
            ok = ok && !s.needed;
        }
        *s.fn = addr;
    }
    LogFmt(missing.empty() ? LOG_INFO : LOG_WARN, "GNM test: entry points %s%s", missing.empty() ? "all found" : "missing:", missing.c_str());
    s_loaded = ok ? 1 : -1;
    return ok;
}

} // namespace

void GnmTestLevels(SDL_Renderer *r, int level);

void GnmTestRun(SDL_Renderer *r)
{
    // The trailer's GNM conversion (avplayer_zerocopy=2, the default with the GPU renderer): driver, memory and compute queue at start-up, as
    // in every console run that played (25 MB of direct memory, ~ms).
    std::string zc = DownloadOptionString("avplayer_zerocopy");
    if ((zc.empty() || zc == "2") && RenderGpuActive())
        GnmVideoInit();
    VdecBenchStart(); // download_options.txt vdec_bench=N only (vdec_bench.hpp)
    std::string opt = DownloadOptionString("gnm_test");
    int level = atoi(opt.c_str());
    if (level <= 0)
        return;
    LogFmt(LOG_INFO, "GNM test: level %d (gnm_test=%s), renderer %s", level, opt.c_str(), RenderGpuActive() ? "GPU (Piglet)" : "CPU");
    GnmTestLevels(r, level);
}

void GnmStress(SDL_Renderer *r, bool sync);

void GnmTestLevels(SDL_Renderer *r, int level)
{
    if (!LoadDriver())
        return;
    if (!MapMemory())
    {
        LogFmt(LOG_WARN, "GNM test: no memory (or above 40 bits): stopped");
        return;
    }
    if (level >= 6)
    {
        GnmStress(r, level == 7);
        return;
    }
    uint32_t *dcb = (uint32_t *)s_ctl;

    // 1: a label and two timestamps.
    {
        Pm4 c(dcb, kDcbDwords);
        BeginStep(c, 0);
        if (!SubmitStep(c, 0, "step 1 (label)"))
        {
            LogFmt(LOG_WARN, "GNM test: result: GnmDriver can't run work next to Piglet here");
            return;
        }
    }
    LogFmt(LOG_INFO, "GNM test: result: GnmDriver runs work next to Piglet (level 1 passed)");
}

// ---- trailer conversion (avplayer_zerocopy=2) ----
namespace
{
const int kVideoMaxW = 1920, kVideoMaxH = 1088;
uint8_t *s_vtex = nullptr; // GnmVideoSlots() RGBA targets in WC_GARLIC, kVideoMaxW x kVideoMaxH each
size_t s_vslot = 0;
bool s_vOk = false, s_vTried = false;
bool s_vNoL2 = false; // avplayer_gnm_l2=0
bool s_vKeepCs = false; // avplayer_gnm_keepcs=1
bool s_vInvalidate = true; // avplayer_gnm_inv=0: no cache invalidation over the source frame
int s_vQueue = 0;       // the mapped compute queue (virtual id), 0 = none
uint32_t s_vQueuePrio = 1; // avplayer_gnm_prio: pipe priority of our compute queue (0 low, 1 medium = above the graphics pipe)
uint32_t s_vRingW = 0;  // write offset in the ring, dwords
uint64_t s_vSubmitUs[3];
} // namespace

namespace
{
// A GCN buffer descriptor (V#): base, stride (0 = raw bytes), records (elements when strided, else bytes), XYZW, the given formats (raw
// loads and stores only need a valid data format; out of range, a load reads 0 and a store is dropped).
void BufferDesc(uint32_t d[4], uint64_t base, uint32_t stride, uint32_t records, uint32_t dataFormat, uint32_t numFormat)
{
    d[0] = (uint32_t)base;
    d[1] = (uint32_t)((base >> 32) & 0xFFFF) | (stride & 0x3FFF) << 16;
    d[2] = records;
    d[3] = 4 | 5 << 3 | 6 << 6 | 7 << 9 | (numFormat & 7) << 12 | (dataFormat & 0xF) << 15;
}

// The trailer conversion as a compute dispatch (assets/gnm/nv12_cs.ll: 64 threads a group, 4 pixels a thread): the driver's compute default
// state, the shader, user data s0-3 the source (Y then UV, raw), s4-7 the target (raw), s8-11 the constants, a CS partial flush.
bool BuildDispatch(Pm4 &c, int slot, const uint8_t *y, const uint8_t *uv, int pitch, int w, int h, bool bt709, bool fullRange)
{
    uint32_t *p = c.Reserve(256);
    int rc = p ? g.dispatchInit(p, 256) : -1;
    if (rc != 256)
    {
        LogFmt(LOG_WARN, "GNM video: sceGnmDispatchInitDefaultHardwareState returned %d (want 256)", rc);
        return false;
    }
    if (memcmp(s_ctl + kVideoCsOff, kGnmNv12CsCode, sizeof(kGnmNv12CsCode)) != 0)
        memcpy(s_ctl + kVideoCsOff, kGnmNv12CsCode, sizeof(kGnmNv12CsCode));
    uint32_t cs[7];
    memcpy(cs, kGnmNv12CsRegs, sizeof(cs));
    cs[0] = (uint32_t)(Addr(s_ctl + kVideoCsOff) >> 8), cs[1] = 0;
    p = c.Reserve(25);
    int rcCs = p ? g.setCs(p, 25, cs, 0) : -1;
    uint32_t uvOffset = (uint32_t)(uv - y), dstPitch = (uint32_t)GnmVideoPitch(w);
    volatile uint32_t *cb = (volatile uint32_t *)(s_ctl + kVideoCbOff + 256 * slot);
    cb[0] = (uint32_t)pitch, cb[1] = uvOffset, cb[2] = dstPitch, cb[3] = (uint32_t)w, cb[4] = (uint32_t)h;
    // The matrix (yuv.cpp): ky, yoff, R's V, G's U and V, B's U.
    YuvMatrix m = MakeYuvMatrix(bt709, fullRange);
    float k[6] = {(float)m.ky, (float)m.yoff, (float)m.kv[0], (float)m.ku[1], (float)m.kv[1], (float)m.ku[2]};
    for (int i = 0; i < 6; i++)
    {
        uint32_t bits;
        memcpy(&bits, &k[i], 4);
        cb[5 + i] = bits;
    }
    uint32_t user[12];
    BufferDesc(user, Addr(y), 0, uvOffset + (uint32_t)pitch * ((h + 1) / 2), 4 /* 32 */, 4 /* UINT */);
    BufferDesc(user + 4, Addr(GnmVideoTarget(slot)), 0, dstPitch * (uint32_t)h * 4, 4 /* 32 */, 4 /* UINT */);
    BufferDesc(user + 8, Addr((const void *)cb), 0, 256, 14, 7 /* FLOAT */);
    p = c.Reserve(2 + 12);
    if (p)
    {
        p[0] = Pm4Header(0x76, 13) | 2; // SET_SH_REG, compute shader type
        p[1] = 0x240;                   // COMPUTE_USER_DATA_0
        memcpy(p + 2, user, sizeof(user));
    }
    p = c.Reserve(9);
    uint32_t groups = (uint32_t)(((w + 3) / 4 + 63) / 64);
    int rcDispatch = p ? g.dispatch(p, 9, groups, (uint32_t)h, 1, 0) : -1;
    p = c.Reserve(2);
    if (p)
    {
        p[0] = Pm4Header(0x46, 1); // EVENT_WRITE
        p[1] = 7 | 4 << 8;         // CS_PARTIAL_FLUSH, event index 4
    }
    static bool s_logged = false;
    if (!s_logged || rcCs || rcDispatch)
        LogFmt(rcCs == 0 && rcDispatch == 0 ? LOG_INFO : LOG_WARN, "GNM video: compute: sceGnmSetCsShaderWithModifier %d, sceGnmDispatchDirect %d (%dx%d groups); "
               "CS RSRC1 %08X RSRC2 %08X threads %u", rcCs, rcDispatch, groups, h, cs[2], cs[3], cs[4]);
    s_logged = true;
    return rcCs == 0 && rcDispatch == 0;
}
// Copies a command buffer into our compute queue's ring at the write offset (a NOP to the end first if it doesn't fit before the wrap) and
// rings the doorbell. Everything before was finished (one conversion at a time), so the GPU has read the ring up to the write offset.
int RingSubmit(const uint32_t *cmd, uint32_t n)
{
    uint32_t *ring = (uint32_t *)(s_ctl + kVideoRingOff);
    volatile uint32_t *rp = (volatile uint32_t *)(s_ctl + kVideoReadPtrOff);
    FreshLine(rp);
    if (*rp != s_vRingW)
    {
        static int s_warned = 0;
        if (s_warned++ < 5)
            LogFmt(LOG_WARN, "GNM video: compute queue read offset %u, write offset %u: not caught up", *rp, s_vRingW);
    }
    if (n + 2 > kVideoRingDw)
        return -1;
    if (s_vRingW + n + 2 > kVideoRingDw)
    {
        // Never leaves less than 2 dwords before the end, so the padding is always a whole NOP packet.
        uint32_t left = (uint32_t)kVideoRingDw - s_vRingW;
        ring[s_vRingW] = Pm4Header(PM4_NOP, (int)left - 1);
        s_vRingW = 0;
    }
    memcpy(ring + s_vRingW, cmd, n * 4);
    s_vRingW = (s_vRingW + n) & ((uint32_t)kVideoRingDw - 1);
    _mm_sfence();
    g.dingDong((uint32_t)s_vQueue, s_vRingW);
    return 0;
}
} // namespace

bool GnmVideoInit()
{
    if (s_vTried)
        return s_vOk;
    s_vTried = true;
    s_vNoL2 = DownloadOptionString("avplayer_gnm_l2") == "0";
    s_vKeepCs = DownloadOptionString("avplayer_gnm_keepcs") == "1";
    s_vInvalidate = DownloadOptionString("avplayer_gnm_inv") != "0";
    s_vQueuePrio = DownloadOptionString("avplayer_gnm_prio") == "0" ? 0 : 1;
    // A compute dispatch on our own compute queue: the only way that never stalled next to AvPlayer's decoder (which puts its own command
    // buffers on the graphics ring).
    LogFmt(LOG_INFO, "GNM video: L2 actions %s (avplayer_gnm_l2), compute registers %s (avplayer_gnm_keepcs)", s_vNoL2 ? "off" : "on",
           s_vKeepCs ? "left alone" : "reset by the default state");
    if (!LoadDriver() || !g.setCs || !g.dispatch || !g.dispatchInit || !g.dingDong || (!g.mapCqPrio && !g.mapCq) || !MapMemory())
    {
        LogFmt(LOG_WARN, "GNM video: GnmDriver or its memory unavailable");
        return false;
    }
    s_vslot = ((size_t)kVideoMaxW * kVideoMaxH * 4 + 0xFFFF) & ~(size_t)0xFFFF;
    size_t total = (s_vslot * GnmVideoSlots() + 0x1FFFFF) & ~(size_t)0x1FFFFF;
    s_vtex = MapDirect(total, 3 /* WC_GARLIC */, "video targets");
    if (!s_vtex || (Addr(s_vtex) + total) >> 40)
        return false;
    for (int i = 0; i < GnmVideoSlots(); i++)
    {
        volatile uint32_t *l = Label(kVideoLabelStep + i);
        for (int k = 0; k < 16; k++)
            l[k] = 0;
        l[1] = 1; // "done" (nothing pending)
    }
    {
        // A queue the decoder (libSceVdecSavc: its own DCBs on the graphics ring and compute queues) is unlikely to use; medium pipe priority
        // (above the graphics pipe) where the module has it.
        static const uint8_t kTry[][2] = {{6, 7}, {5, 7}, {4, 7}, {6, 3}, {3, 7}, {2, 7}};
        memset(s_ctl + kVideoRingOff, 0, kVideoRingDw * 4);
        volatile uint32_t *rp = (volatile uint32_t *)(s_ctl + kVideoReadPtrOff);
        int vq = -1;
        for (size_t i = 0; i < sizeof(kTry) / sizeof(kTry[0]) && vq <= 0; i++)
        {
            *rp = 0; // the module doesn't reset it (it read 0xFFFFFFFF when preset so): ours until the GPU writes it
            vq = g.mapCqPrio ? g.mapCqPrio(kTry[i][0], kTry[i][1], s_ctl + kVideoRingOff, kVideoRingDw, (void *)rp, s_vQueuePrio)
                             : g.mapCq ? g.mapCq(kTry[i][0], kTry[i][1], s_ctl + kVideoRingOff, kVideoRingDw, (void *)rp) : -1;
            LogFmt(vq > 0 ? LOG_INFO : LOG_WARN, "GNM video: compute queue pipe %d queue %d%s -> %d (0x%08X), read pointer %08X", kTry[i][0], kTry[i][1],
                   g.mapCqPrio ? " (medium priority)" : "", vq, (unsigned)vq, *rp);
        }
        if (vq <= 0 || !g.dingDong)
        {
            LogFmt(LOG_WARN, "GNM video: no compute queue: GNM conversion off");
            return false;
        }
        s_vQueue = vq;
        s_vRingW = 0;
    }
    s_vOk = true;
    return true;
}

int GnmVideoSlots()
{
    return 3;
}

int GnmVideoPitch(int w)
{
    return (w + 63) & ~63;
}

uint8_t *GnmVideoTarget(int slot)
{
    return s_vtex ? s_vtex + s_vslot * slot : nullptr;
}

bool GnmVideoConvert(int slot, const uint8_t *y, const uint8_t *uv, int pitch, int w, int h, bool bt709, bool fullRange)
{
    if (!s_vOk || slot < 0 || slot >= GnmVideoSlots())
        return false;
    if (w > kVideoMaxW || h > kVideoMaxH || w < 2 || h < 2 || pitch % 64 || (Addr(y) & 0xFF) || (Addr(uv) & 0xFF) || (Addr(y) >> 40))
    {
        LogFmt(LOG_WARN, "GNM video: frame %dx%d pitch %d at %p/%p not convertible (max %dx%d, pitch a multiple of 64, 256-byte aligned planes)", w, h,
               pitch, (const void *)y, (const void *)uv, kVideoMaxW, kVideoMaxH);
        return false;
    }
    volatile uint32_t *l = Label(kVideoLabelStep + slot);
    if (!l[1] && !(l[4] | l[5]))
    {
        LogFmt(LOG_WARN, "GNM video: slot %d is still being converted", slot);
        return false;
    }
    for (int k = 0; k < 16; k++)
        l[k] = 0;
    Pm4 c((uint32_t *)(s_ctl + kVideoDcbOff + 0x10000 * slot), 0x10000 / 4);
    // avplayer_gnm_l2=0: no GPU L2 write-back/invalidate of ours (the decoder's compute queues use the same L2 meanwhile): the closing
    // RELEASE_MEM has no cache action, and the TC_ACTION bit of the driver's default-state ACQUIRE_MEM is cleared. Nothing but the GPU reads
    // the targets in the trailer (Piglet samples them through the same L2).
    Pm4ReleaseMem(c, Addr((const void *)(l + 2)), EOP_DATA_GLOBAL_CLOCK, 0, 0);
    // The frame was written by the decoder's own compute work (libSceVideodec2, another queue): our L1/L2 may still hold lines of what the
    // same buffer held frames ago. Invalidate them over the source before reading it (avplayer_gnm_inv=0 skips it).
    if (s_vInvalidate)
        Pm4AcquireMem(c, 1u << 22 | 1u << 23, Addr(y) & ~(uint64_t)0xFF, (uint64_t)(uv - y) + (uint64_t)pitch * ((h + 1) / 2) + 0x100);
    uint32_t initAt = c.n + 0;
    if (!BuildDispatch(c, slot, y, uv, pitch, w, h, bt709, fullRange))
        return false;
    if (s_vNoL2)
        for (uint32_t i = initAt; i + 1 < initAt + 256 && i + 1 < c.n; i++)
            if (c.buf[i] == 0xC0055800) // ACQUIRE_MEM: CP_COHER_CNTL follows; bit 23 = TC_ACTION_ENA (L2)
                c.buf[i + 1] &= ~(1u << 23);
    // avplayer_gnm_keepcs=1: the driver's default state also writes the compute dispatch registers COMPUTE_RESOURCE_LIMITS (SH 0x215) and
    // COMPUTE_STATIC_THREAD_MGMT_SE0/1 (0x216/0x217); SH registers outlive our command buffer, and the decoder (libSceVdecSavc, GnmDriver
    // compute) may rely on its own values: those three writes become NOPs.
    if (s_vKeepCs)
        for (uint32_t i = initAt; i + 2 < initAt + 256 && i + 2 < c.n; i++)
            if (c.buf[i] == 0xC0017600 && c.buf[i + 1] >= 0x215 && c.buf[i + 1] <= 0x217)
                c.buf[i] = Pm4Header(PM4_NOP, 2);
    Pm4ReleaseMem(c, Addr((const void *)(l + 4)), EOP_DATA_GLOBAL_CLOCK, 0, s_vNoL2 ? 0 : 0x38);
    uint32_t bad = 0;
    if (c.overflow || Pm4Walk(c.buf, c.n, &bad) < 0)
    {
        LogFmt(LOG_WARN, "GNM video: command buffer malformed at dword %u", bad);
        return false;
    }
    int rc = RingSubmit(c.buf, c.n);
    s_vSubmitUs[slot] = NowUs();
    static int s_logged = 0;
    if (rc != 0 || s_logged++ == 0)
        LogFmt(rc == 0 ? LOG_INFO : LOG_WARN, "GNM video: first conversion %dx%d pitch %d -> slot %d (%p, pitch %d): %u dwords, submit %d",
               w, h, pitch, slot, (void *)GnmVideoTarget(slot), GnmVideoPitch(w), c.n, rc);
    if (rc != 0)
    {
        l[1] = 1;
        return false;
    }
    return true;
}

void GnmVideoLogLabels(const char *why)
{
    if (!s_vOk)
        return;
    for (int i = 0; i < GnmVideoSlots(); i++)
    {
        volatile uint32_t *l = Label(kVideoLabelStep + i);
        LogFmt(LOG_WARN, "GNM video (%s): slot %d label %08X %08X start %08X%08X end %08X%08X (%llu us since its submit)", why, i, l[0], l[1], l[3],
               l[2], l[5], l[4], (unsigned long long)(s_vSubmitUs[i] ? NowUs() - s_vSubmitUs[i] : 0));
    }
}


int GnmVideoDone(int slot, uint64_t *gpuUs, uint64_t *latencyUs)
{
    if (!s_vOk || slot < 0 || slot >= GnmVideoSlots())
        return -1;
    volatile uint32_t *l = Label(kVideoLabelStep + slot);
    FreshLine(l);
    uint64_t end = l[4] | (uint64_t)l[5] << 32, start = l[2] | (uint64_t)l[3] << 32;
    if (latencyUs)
        *latencyUs = s_vSubmitUs[slot] ? NowUs() - s_vSubmitUs[slot] : 0;
    if (!end)
        return l[1] ? 1 : 0;
    if (gpuUs)
        *gpuUs = end > start && start ? (end - start) / 100 : 0;
    if (latencyUs)
        *latencyUs = NowUs() - s_vSubmitUs[slot];
    return 1;
}

// gnm_test=6 (overlapped) / 7 (synchronous): 900 conversions of a 1080p frame (the trailer's GnmVideoConvert, slots in turn) while Piglet
// shows the previous result full screen and presents every frame, without AvPlayer: does a conversion hang the GPU by itself next to Piglet's
// work? Logged every 60 conversions; stops at the first one not done in 500 ms (with the labels).
void GnmStress(SDL_Renderer *r, bool sync)
{
    LogFmt(LOG_INFO, "GNM test: stress %s: 900 conversions of 1920x1080 next to Piglet", sync ? "synchronous" : "overlapped");
    if (!GnmVideoInit())
        return;
    uint8_t *big = MapDirect(0x400000, 3, "1080p frame", 0x200000);
    if (!big)
        return;
    const int W = 1920, H = 1080, P = 1920, AH = 1088;
    uint8_t *yp = big, *uvp = big + (size_t)P * AH;
    for (int y = 0; y < AH; y++)
        for (int x = 0; x < P; x++)
            yp[(size_t)y * P + x] = (uint8_t)(16 + ((x + y) & 255) * 219 / 255);
    for (size_t i = 0; i < (size_t)P * AH / 2; i++)
        uvp[i] = (uint8_t)(64 + (i & 127));
    _mm_sfence();
    SDL_Rect full = {0, 0, 1920, 1080};
    uint64_t gpuSum = 0, latSum = 0, latMax = 0, t0 = NowUs();
    int n = 0;
    for (int i = 0; i < 900; i++)
    {
        int slot = i % 3;
        if (!GnmVideoConvert(slot, yp, uvp, P, W, H))
        {
            LogFmt(LOG_WARN, "GNM test: stress: conversion %d not submitted", i);
            return;
        }
        uint64_t gpu = 0, lat = 0;
        int d = 0;
        if (sync)
            while ((d = GnmVideoDone(slot, &gpu, &lat)) == 0 && lat < 500000)
                usleep(100);
        if (i > 0 && RenderGpuActive())
        {
            RenderGlBeginFrame();
            RenderGnmShow(r, GnmVideoTarget((i + 2) % 3), W, H, GnmVideoPitch(W), full);
            GpuPresent();
        }
        if (!sync)
            while ((d = GnmVideoDone(slot, &gpu, &lat)) == 0 && lat < 500000)
                usleep(100);
        if (d != 1)
        {
            LogFmt(LOG_WARN, "GNM test: stress: conversion %d (slot %d) NOT done after %llu us", i, slot, (unsigned long long)lat);
            GnmVideoLogLabels("stress");
            return;
        }
        gpuSum += gpu, latSum += lat, latMax = std::max(latMax, lat), n++;
        if ((i + 1) % 60 == 0)
        {
            LogFmt(LOG_INFO, "GNM test: stress: %d conversions, %.1f s; last 60: GPU %.2f ms avg, submit-to-done %.2f ms avg / %.2f max", i + 1,
                   (NowUs() - t0) / 1e6, gpuSum / 1000.0 / n, latSum / 1000.0 / n, latMax / 1000.0);
            gpuSum = latSum = latMax = 0, n = 0;
        }
    }
    LogFmt(LOG_INFO, "GNM test: stress %s: 900 conversions done in %.1f s: passed", sync ? "synchronous" : "overlapped", (NowUs() - t0) / 1e6);
}
