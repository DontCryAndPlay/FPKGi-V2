// Host test of the hand-written PM4 packets of the GNM test (src/gnm_pm4.hpp) and of the shader registers in src/gnm_shaders.inc.
#include "../src/gnm_pm4.hpp"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "../src/gnm_shaders.inc"

static int s_fail = 0;
#define CHECK(c)                                                                                                                           \
    do                                                                                                                                     \
    {                                                                                                                                      \
        if (!(c))                                                                                                                          \
        {                                                                                                                                  \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                                            \
            s_fail++;                                                                                                                      \
        }                                                                                                                                  \
    } while (0)

// What the driver's helpers leave: a run of packets of exactly n dwords (here one NOP).
static void FakeDriver(Pm4 &c, uint32_t n)
{
    uint32_t *p = c.Reserve(n);
    p[0] = Pm4Header(PM4_NOP, n - 1);
    for (uint32_t i = 1; i < n; i++)
        p[i] = 0;
}

int main()
{
    static uint32_t buf[0x4000];
    Pm4 c(buf, 0x4000);
    const uint64_t label = 0x2001234500ull, rt = 0x2000100000ull;
    Pm4EndOfPipe(c, label + 8, EOP_DATA_GLOBAL_CLOCK, 0);
    uint32_t v = 0xC0FFEE;
    Pm4WriteData(c, label, &v, 1);
    // The packets the report gives verbatim.
    CHECK(buf[0] == 0xC0044700 && buf[1] == (0x14 | 0x500 | 0x38000) && buf[2] == 0x01234508 && buf[3] == (0x20 | 3u << 29));
    CHECK(buf[6] == 0xC0033700 && buf[7] == 0x500 && buf[8] == 0x01234500 && buf[9] == 0x20 && buf[10] == 0xC0FFEE);
    FakeDriver(c, 256);
    uint32_t at = c.n;
    Pm4RenderTarget(c, rt, 256, 256, 256);
    CHECK(buf[at] == 0xC00B6900 && buf[at + 1] == 0x318);
    CHECK(buf[at + 2] == (uint32_t)(rt >> 8) && buf[at + 3] == 31 && buf[at + 4] == 1023 && buf[at + 6] == 0x8028 && buf[at + 7] == 0x108);
    FakeDriver(c, 29);
    FakeDriver(c, 40);
    at = c.n;
    Pm4PrimitiveType(c, PRIM_TRISTRIP);
    CHECK(buf[at] == 0xC0017900 && buf[at + 1] == 0x10000242 && buf[at + 2] == 6);
    FakeDriver(c, 7);
    Pm4EndOfPipe(c, label + 16, EOP_DATA_GLOBAL_CLOCK, 0);
    CHECK(!c.overflow);
    int packets = Pm4Walk(buf, c.n);
    printf("draw command buffer: %u dwords, %d packets\n", c.n, packets);
    CHECK(packets > 20);
    // Malformed: a count past the end, a type-0 dword.
    uint32_t bad = 0;
    CHECK(Pm4Walk(buf, c.n - 1, &bad) < 0);
    buf[at] = 0;
    CHECK(Pm4Walk(buf, c.n, &bad) < 0 && bad == at);
    // Overflow.
    Pm4 small(buf, 8);
    Pm4WriteData(small, label, buf, 8);
    CHECK(small.overflow && small.n == 0);
    // A 64-dword row of the CP pattern.
    Pm4 r(buf, 0x4000);
    Pm4WriteData(r, label, buf + 0x100, 64);
    CHECK(buf[0] == 0xC0423700 && Pm4Walk(buf, r.n) == 1);
    // The compute shader: PGM_HI to patch, 12 user SGPRs + work group x/y (RSRC2), no scratch, 64x1x1 threads, ends in s_endpgm, fits
    // the 4 KB before the constants.
    CHECK(kGnmNv12CsRegs[1] == 0xFFFFFFFF && kGnmNv12CsRegs[3] == (12u << 1 | 1u << 7 | 1u << 8));
    CHECK(kGnmNv12CsRegs[4] == 64 && kGnmNv12CsRegs[5] == 1 && kGnmNv12CsRegs[6] == 1);
    CHECK(((kGnmNv12CsRegs[2] >> 6) & 15) * 8 + 8 >= 16 && sizeof(kGnmNv12CsCode) < 0x1000 && sizeof(kGnmNv12CsCode) % 4 == 0);
    uint32_t last = 0;
    for (size_t i = 0; i + 4 <= sizeof(kGnmNv12CsCode); i += 4)
    {
        memcpy(&last, kGnmNv12CsCode + i, 4);
        if (last == 0xBF810000) // s_endpgm
            break;
    }
    CHECK(last == 0xBF810000);
    if (s_fail)
        return 1;
    printf("gnm_pm4_test: ok\n");
    return 0;
}
