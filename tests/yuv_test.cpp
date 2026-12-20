// Host test of the NV12 -> RGB plans (src/yuv.cpp): the blending passes the GPU runs, modelled in 8 bits, and the
// CPU conversion, against the exact formula.
#include "../src/yuv.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <vector>

int main()
{
    int fails = 0;
    for (int bt709 = 0; bt709 < 2; bt709++)
        for (int full = 0; full < 2; full++)
        {
            YuvMatrix m = MakeYuvMatrix(bt709, full);
            YuvPlan p = MakeYuvPlan(m);
            int worstModel = 0, worstCpu = 0, ly = full ? 0 : 16, hy = full ? 255 : 235, lc = full ? 0 : 16, hc = full ? 255 : 240;
            for (int y = ly; y <= hy; y += 3)
                for (int u = lc; u <= hc; u += 4)
                    for (int v = lc; v <= hc; v += 4)
                    {
                        int ref[3], got[3];
                        YuvToRgb(m, y, u, v, ref);
                        YuvPlanModel(p, y, u, v, got);
                        uint8_t py[2] = {(uint8_t)y, (uint8_t)y}, puv[2] = {(uint8_t)u, (uint8_t)v}, rgba[8];
                        Nv12ToRgba(m, py, puv, 2, 2, 1, rgba, 8);
                        for (int c = 0; c < 3; c++)
                        {
                            int dm = abs(got[c] - ref[c]), dc = abs(rgba[c] - ref[c]);
                            if (dm > worstModel)
                                worstModel = dm;
                            if (dc > worstCpu)
                                worstCpu = dc;
                        }
                    }
            printf("yuv %s %s: %zu chroma passes, GPU model max error %d, CPU max error %d\n", bt709 ? "BT.709" : "BT.601",
                   full ? "full" : "limited", p.chroma.size(), worstModel, worstCpu);
            if (worstModel > 4 || worstCpu > 2)
                fails++;
        }
    // The SSE2 path on frames with odd shapes (widths not a multiple of 16, odd heights) against the formula and the scalar one.
    for (int bt709 = 0; bt709 < 2; bt709++)
        for (int full = 0; full < 2; full++)
        {
            YuvMatrix m = MakeYuvMatrix(bt709, full);
            const int shapes[][2] = {{64, 32}, {70, 33}, {854, 480}, {18, 3}, {1920, 8}};
            int worstRef = 0, worstScalar = 0;
            for (auto &shape : shapes)
            {
                int w = shape[0], h = shape[1], pitch = (w + 7) & ~7;
                std::vector<uint8_t> yp((size_t)pitch * h), uvp((size_t)pitch * ((h + 1) / 2)), a((size_t)w * h * 4), b((size_t)w * h * 4);
                srand(w * 31 + h);
                for (auto &v : yp)
                    v = (uint8_t)(full ? rand() % 256 : 16 + rand() % 220);
                for (auto &v : uvp)
                    v = (uint8_t)(full ? rand() % 256 : 16 + rand() % 225);
                Nv12ToRgba(m, yp.data(), uvp.data(), pitch, w, h, a.data(), w * 4);
                Nv12ToRgbaScalar(m, yp.data(), uvp.data(), pitch, w, h, b.data(), w * 4);
                for (int row = 0; row < h; row++)
                    for (int x = 0; x < w; x++)
                    {
                        int ref[3];
                        YuvToRgb(m, yp[(size_t)row * pitch + x], uvp[(size_t)(row / 2) * pitch + (x & ~1)], uvp[(size_t)(row / 2) * pitch + (x & ~1) + 1], ref);
                        const uint8_t *pa = &a[((size_t)row * w + x) * 4], *pb = &b[((size_t)row * w + x) * 4];
                        for (int c = 0; c < 3; c++)
                        {
                            worstRef = abs(pa[c] - ref[c]) > worstRef ? abs(pa[c] - ref[c]) : worstRef;
                            worstScalar = abs(pa[c] - pb[c]) > worstScalar ? abs(pa[c] - pb[c]) : worstScalar;
                        }
                        if (pa[3] != 255)
                            fails++;
                    }
            }
            printf("yuv SIMD %s %s: max error vs the formula %d, vs the scalar version %d\n", bt709 ? "BT.709" : "BT.601", full ? "full" : "limited",
                   worstRef, worstScalar);
            if (worstRef > 2 || worstScalar > 3)
                fails++;
        }
    if (fails)
    {
        printf("yuv_test: FAILED\n");
        return 1;
    }
    printf("yuv_test: ok\n");
    return 0;
}
