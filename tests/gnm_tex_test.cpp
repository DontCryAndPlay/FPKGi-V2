// Host test for src/gnm_tex.hpp: patching a descriptor changes the address, size, pitch and tiling and nothing else.
#include "../src/gnm_tex.hpp"

#include <stdio.h>
#include <string.h>

int main()
{
    int fails = 0;
    // A descriptor like a 64x32 8-bit texture: format 8, unorm, 2D, swizzle (R,R,R,1), tiled (index 13), pitch 64.
    uint32_t d[8] = {0x00123456u, (uint32_t)(GNM_FMT_8 << 20) | 0x00000200u | 0x3u, (uint32_t)(63 | (31 << 14)),
                     (uint32_t)(4 | (4 << 3) | (4 << 6) | (1 << 9) | (13 << 20) | (1 << 25) | (GNM_TYPE_2D << 28)), (uint32_t)(63 << 13), 0, 0, 0};
    if (!GnmLooksLike8BitTexture(d, 64, 32))
    {
        printf("FAIL: template not recognised\n");
        fails++;
    }
    uint32_t before[8];
    memcpy(before, d, sizeof(d));
    const uint64_t addr = 0x000000020FE00000ull + 0x1FE000;
    GnmPatchLinear(d, addr, 1920, 1088, 1920);
    GnmTexInfo t = GnmDecode(d);
    if (t.addr != addr || t.width != 1920 || t.height != 1088 || t.pitch != 1920 || t.tiling != GNM_TILE_LINEAR_ALIGNED || t.baseLevel != 0 ||
        t.lastLevel != 0)
    {
        printf("FAIL: patched fields %llx %d %d %d tiling %d\n", (unsigned long long)t.addr, t.width, t.height, t.pitch, t.tiling);
        fails++;
    }
    if ((d[3] >> 25) & 1)
    {
        printf("FAIL: pow2 pad kept\n");
        fails++;
    }
    // Untouched: format, number format, type, swizzle, min lod, the high dwords.
    if (t.dataFormat != GNM_FMT_8 || t.numFormat != GNM_NUM_UNORM || t.type != GNM_TYPE_2D || (d[3] & 0xFFF) != (before[3] & 0xFFF) ||
        ((d[1] >> 8) & 0xFFF) != ((before[1] >> 8) & 0xFFF) || d[5] != before[5] || d[6] != before[6] || d[7] != before[7])
    {
        printf("FAIL: untouched fields changed\n");
        fails++;
    }
    // A high address (bits 47:40) and the largest sizes.
    GnmPatchLinear(d, 0x0000FF1234567800ull, 16384, 16384, 16384);
    t = GnmDecode(d);
    if (t.addr != 0x0000FF1234567800ull || t.width != 16384 || t.height != 16384 || t.pitch != 16384)
    {
        printf("FAIL: limits\n");
        fails++;
    }
    if (fails)
        return 1;
    printf("gnm_tex_test: ok\n");
    return 0;
}
