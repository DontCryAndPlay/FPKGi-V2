#pragma once

#include <stdint.h>
#include <string.h>

// PM4 type-3 packets for the GNM test (gnm_video.cpp), written by hand: no Sony library is linked.
// Header: 0xC0000000 | (body dwords - 1) << 16 | opcode << 8. The packet layouts were read in what GnmDriver 4.50 and Piglet emit
// (read in the modules; EVENT_WRITE_EOP in Piglet at 0x789F0); register offsets are CIK's (context registers from 0xA000, SH from
// 0x2C00, as SET_*_REG offsets), field values from AMD's public register documentation (Mesa sid.h). Pure code: tests/gnm_pm4_test.cpp.
enum
{
    PM4_NOP = 0x10,
    PM4_WRITE_DATA = 0x37,
    PM4_EVENT_WRITE_EOP = 0x47,
    PM4_SET_CONTEXT_REG = 0x69,
    PM4_SET_SH_REG = 0x76,
    PM4_SET_UCONFIG_REG = 0x79,
};

inline uint32_t Pm4Header(int opcode, int bodyDwords)
{
    return 0xC0000000u | (uint32_t)(bodyDwords - 1) << 16 | (uint32_t)opcode << 8;
}

// A command buffer being written: cap dwords at buf. Reserve returns null (and sets overflow) when it doesn't fit.
struct Pm4
{
    uint32_t *buf;
    uint32_t cap, n;
    bool overflow;
    Pm4(uint32_t *b, uint32_t c) : buf(b), cap(c), n(0), overflow(false) {}
    uint32_t *Reserve(uint32_t dw)
    {
        if (overflow || n + dw > cap)
        {
            overflow = true;
            return nullptr;
        }
        uint32_t *p = buf + n;
        n += dw;
        return p;
    }
};

// WRITE_DATA to memory (DST_SEL 5, what the driver itself writes): count dwords at addr (4-byte aligned).
inline void Pm4WriteData(Pm4 &c, uint64_t addr, const uint32_t *data, uint32_t count)
{
    uint32_t *p = c.Reserve(4 + count);
    if (!p)
        return;
    p[0] = Pm4Header(PM4_WRITE_DATA, 3 + count);
    p[1] = 0x500;
    p[2] = (uint32_t)addr;
    p[3] = (uint32_t)(addr >> 32);
    memcpy(p + 4, data, count * 4);
}

enum
{
    EOP_DATA_32 = 1,         // the low dword of data
    EOP_DATA_64 = 2,         // data
    EOP_DATA_GLOBAL_CLOCK = 3, // the 100 MHz global clock (kEventWriteSourceGlobalClockCounter)
};

// EVENT_WRITE_EOP CACHE_FLUSH_AND_INV_TS (0x14): once everything before it is done, CB/DB flushed and L1/L2 written back and invalidated
// (cache action 0x38, kCacheActionWriteBackAndInvalidateL1andL2), writes data (dataSel) to addr (8-byte aligned) bypassing L2.
// Fields as Piglet builds them: dw1 = event | 5 << 8 (EVENT_INDEX) | action << 12, dw3 = addr bits 47:32 | DATA_SEL << 29.
inline void Pm4EndOfPipe(Pm4 &c, uint64_t addr, int dataSel, uint64_t data, uint32_t cacheAction = 0x38)
{
    uint32_t *p = c.Reserve(6);
    if (!p)
        return;
    p[0] = Pm4Header(PM4_EVENT_WRITE_EOP, 5);
    p[1] = 0x14 | 5 << 8 | (cacheAction & 0x3F) << 12;
    p[2] = (uint32_t)addr & ~7u;
    p[3] = ((uint32_t)(addr >> 32) & 0xFFFF) | (uint32_t)dataSel << 29;
    p[4] = (uint32_t)data;
    p[5] = (uint32_t)(data >> 32);
}

// RELEASE_MEM (compute queues, CIK): like the end-of-pipe event above, for a queue of its own (sceGnmMapComputeQueue): once everything before
// it is done (CACHE_FLUSH_AND_INV_TS, index 5, cache action as above), writes data (dataSel) to addr (8-byte aligned) in memory.
// dw1 = event | index << 8 | action << 12, dw2 = DST_SEL 0 | INT_SEL 0 | DATA_SEL << 29, dw3/4 address, dw5/6 data.
inline void Pm4ReleaseMem(Pm4 &c, uint64_t addr, int dataSel, uint64_t data, uint32_t cacheAction = 0)
{
    uint32_t *p = c.Reserve(7);
    if (!p)
        return;
    p[0] = Pm4Header(0x49, 6);
    p[1] = 0x14 | 5 << 8 | (cacheAction & 0x3F) << 12;
    p[2] = (uint32_t)dataSel << 29;
    p[3] = (uint32_t)addr & ~7u;
    p[4] = (uint32_t)(addr >> 32) & 0xFFFF;
    p[5] = (uint32_t)data;
    p[6] = (uint32_t)(data >> 32);
}

// ACQUIRE_MEM (as Piglet's Gnm_acquireMem writes it): CP_COHER_CNTL actions over [base, base + size) (256-byte units),
// poll interval 0xA. TCL1_ACTION_ENA (bit 22) invalidates the shader L1s, TC_ACTION_ENA (bit 23) writes back and invalidates the L2.
inline void Pm4AcquireMem(Pm4 &c, uint32_t coherCntl, uint64_t base, uint64_t size)
{
    uint32_t *p = c.Reserve(7);
    if (!p)
        return;
    p[0] = Pm4Header(0x58, 6);
    p[1] = coherCntl;
    p[2] = (uint32_t)((size + 255) >> 8);
    p[3] = 0;
    p[4] = (uint32_t)(base >> 8);
    p[5] = 0;
    p[6] = 0xA;
}

// SET_CONTEXT_REG: count consecutive context registers from reg (offset from 0xA000).
inline void Pm4Context(Pm4 &c, uint32_t reg, const uint32_t *v, int count)
{
    uint32_t *p = c.Reserve(2 + count);
    if (!p)
        return;
    p[0] = Pm4Header(PM4_SET_CONTEXT_REG, 1 + count);
    p[1] = reg;
    memcpy(p + 2, v, count * 4);
}

inline void Pm4Context1(Pm4 &c, uint32_t reg, uint32_t v)
{
    Pm4Context(c, reg, &v, 1);
}

inline void Pm4Context2(Pm4 &c, uint32_t reg, uint32_t v0, uint32_t v1)
{
    uint32_t v[2] = {v0, v1};
    Pm4Context(c, reg, v, 2);
}

// SPI_SHADER_USER_DATA_PS_0.. (SH 0x0C): count dwords into the PS's user SGPRs from s0.
inline void Pm4PsUserData(Pm4 &c, const uint32_t *v, int count)
{
    uint32_t *p = c.Reserve(2 + count);
    if (!p)
        return;
    p[0] = Pm4Header(PM4_SET_SH_REG, 1 + count);
    p[1] = 0x0C;
    memcpy(p + 2, v, count * 4);
}

// A GCN image descriptor (T#, 8 dwords) for a linear-aligned 2D texture: dataFormat 1 = 8, 3 = 8_8; UNORM; dstSel = DST_SEL_X | Y << 3 |
// Z << 6 | W << 9 (0 = 0, 1 = 1, 4..7 = channel x..w). addr 256-byte aligned, pitch in texels.
inline void GnmLinearTexture(uint32_t d[8], uint64_t addr, int w, int h, int pitch, int dataFormat, uint32_t dstSel)
{
    d[0] = (uint32_t)(addr >> 8);
    d[1] = (uint32_t)((addr >> 40) & 0xFF) | (uint32_t)dataFormat << 20;
    d[2] = (uint32_t)(w - 1) | (uint32_t)(h - 1) << 14;
    d[3] = dstSel | 8u << 20 | 9u << 28; // tiling index 8 (linear aligned), type 9 (2D), base/last level 0
    d[4] = (uint32_t)(pitch - 1) << 13;
    d[5] = d[6] = d[7] = 0;
}

// VGT_PRIMITIVE_TYPE through SET_UCONFIG_REG, as Piglet writes it (0x10000242).
enum
{
    PRIM_TRISTRIP = 6,
};
inline void Pm4PrimitiveType(Pm4 &c, uint32_t prim)
{
    uint32_t *p = c.Reserve(3);
    if (!p)
        return;
    p[0] = Pm4Header(PM4_SET_UCONFIG_REG, 2);
    p[1] = 0x10000242;
    p[2] = prim;
}

inline uint32_t Pm4Float(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

// Everything a draw into a w x h linear RGBA8 render target at rt (256-byte aligned, rows pitch texels apart, pitch a multiple of 64) needs
// beyond the driver's default hardware state and the shaders: colour target 0, no depth/stencil, no blending, scissors and viewport over it.
inline void Pm4RenderTarget(Pm4 &c, uint64_t rt, int w, int h, int pitch)
{
    // CB_COLOR0_BASE.. (0x318): BASE, PITCH (TILE_MAX = w/8 - 1), SLICE (TILE_MAX = w*h/64 - 1), VIEW, INFO (FORMAT 8_8_8_8 << 2, UNORM,
    // COMP_SWAP STD = R in byte 0, BLEND_CLAMP), ATTRIB (TILE_MODE_INDEX and FMASK_TILE_MODE_INDEX 8 = display linear aligned), 0x31E,
    // CMASK, CMASK_SLICE, FMASK, FMASK_SLICE: 11 registers, as Piglet's setRenderTarget.
    uint32_t cb[11] = {(uint32_t)(rt >> 8), (uint32_t)(pitch / 8 - 1), (uint32_t)(pitch * h / 64 - 1), 0, 0xA << 2 | 1u << 15, 8 | 8 << 5, 0, 0, 0, 0, 0};
    Pm4Context(c, 0x318, cb, 11);
    Pm4Context1(c, 0x08E, 0xF);      // CB_TARGET_MASK: RGBA of target 0
    Pm4Context1(c, 0x1E0, 0);        // CB_BLEND0_CONTROL: no blending
    Pm4Context2(c, 0x010, 0, 0);     // DB_Z_INFO, DB_STENCIL_INFO: invalid formats, no depth/stencil buffer
    Pm4Context1(c, 0x200, 0);        // DB_DEPTH_CONTROL: no tests
    uint32_t br = (uint32_t)w | (uint32_t)h << 16;
    Pm4Context2(c, 0x00C, 0, br);    // PA_SC_SCREEN_SCISSOR_TL/BR
    uint32_t win[4] = {0, 0x80000000u, br, 0xFFFF}; // PA_SC_WINDOW_OFFSET, WINDOW_SCISSOR_TL (WINDOW_OFFSET_DISABLE), BR, CLIPRECT_RULE
    Pm4Context(c, 0x080, win, 4);
    Pm4Context2(c, 0x090, 0x80000000u, br); // PA_SC_GENERIC_SCISSOR_TL/BR
    Pm4Context2(c, 0x094, 0x80000000u, br); // PA_SC_VPORT_SCISSOR_0_TL/BR
    Pm4Context2(c, 0x0B4, Pm4Float(0.0f), Pm4Float(1.0f)); // PA_SC_VPORT_ZMIN_0/ZMAX_0
    // PA_CL_VPORT_XSCALE, XOFFSET, YSCALE, YOFFSET, ZSCALE, ZOFFSET: NDC y = +1 is row 0 of the target.
    uint32_t vp[6] = {Pm4Float(w * 0.5f), Pm4Float(w * 0.5f), Pm4Float(-h * 0.5f), Pm4Float(h * 0.5f), Pm4Float(0.5f), Pm4Float(0.5f)};
    Pm4Context(c, 0x10F, vp, 6);
    Pm4Context1(c, 0x205, 0);        // PA_SU_SC_MODE_CNTL: no culling
    Pm4Context1(c, 0x191, 0);        // SPI_PS_INPUT_CNTL_0: the VS's parameter 0
}

// Host check: the buffer is a chain of type-3 packets that ends exactly at n dwords (a type-0/1/2 dword, or a count past the end, is what
// hangs the command processor). Returns the number of packets, -1 if malformed (*badAt: the dword where it went wrong).
inline int Pm4Walk(const uint32_t *dcb, uint32_t n, uint32_t *badAt = nullptr)
{
    uint32_t i = 0;
    int packets = 0;
    while (i < n)
    {
        if ((dcb[i] >> 30) != 3)
            break;
        i += 2 + ((dcb[i] >> 16) & 0x3FFF);
        packets++;
    }
    if (i == n)
        return packets;
    if (badAt)
        *badAt = i;
    return -1;
}
