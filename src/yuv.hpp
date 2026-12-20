#pragma once

#include <stdint.h>
#include <vector>

// NV12 (the console's video decoder output: Y plane, then interleaved U/V at half size) to RGB.
// The GPU path (render.cpp) has no shader of its own: it adds and subtracts textures times vertex colours
// with blending in 8-bit render targets. This file plans those passes so no partial sum clamps, and has the
// CPU conversion (CPU renderer and fallback) and an exact model of the GPU passes for the host test.
struct YuvMatrix
{
    double ky = 1, yoff = 0;             // R = ky * (Y - yoff) + ku * (U - 0.5) + kv * (V - 0.5), values 0..1
    double ku[3] = {0, 0, 0}, kv[3] = {0, 0, 0}; // per R, G, B
};
YuvMatrix MakeYuvMatrix(bool bt709, bool fullRange);
void YuvToRgb(const YuvMatrix &m, int y, int u, int v, int rgb[3]); // reference, rounded and clamped

// GPU plan. Stage 1 at chroma size: C' = 0.5 + c / 2 per channel (c = the chroma part of the formula), always
// inside 0..1 without clamping on the way. Stage 2 at full size: P = clamp(C' + yk*Y - pc), N = clamp(pc - C' - yk*Y)
// (the positive and negative halves of the rest of the formula). Screen: Y + 2P - 2N.
enum YuvSource
{
    YUV_SRC_WHITE, // a constant: colour only
    YUV_SRC_U,
    YUV_SRC_V,
};
struct YuvPass
{
    YuvSource src;
    bool subtract;     // dst - src, else dst + src
    uint8_t c[3];      // per-channel factor, 0..255 = 0..1
};
struct YuvPlan
{
    uint8_t clear[3];              // stage 1 start value per channel
    std::vector<YuvPass> chroma;   // stage 1 passes, in order
    uint8_t yk = 0;                // stage 2: factor of Y
    uint8_t pc = 128;              // stage 2: the constant (0.5 + offset)
};
YuvPlan MakeYuvPlan(const YuvMatrix &m);
// The plan computed the way 8-bit blending does it (each pass rounded and clamped), for one pixel.
void YuvPlanModel(const YuvPlan &p, int y, int u, int v, int rgb[3]);

// CPU conversion, nearest chroma, fixed point. out: R, G, B, A bytes (SDL's ABGR8888).
// Uses SSE2 (16 pixels per step) when available; Nv12ToRgbaScalar is the plain version (the tests compare them).
void Nv12ToRgba(const YuvMatrix &m, const uint8_t *y, const uint8_t *uv, int pitch, int w, int h, uint8_t *out, int outPitch);
void Nv12ToRgbaScalar(const YuvMatrix &m, const uint8_t *y, const uint8_t *uv, int pitch, int w, int h, uint8_t *out, int outPitch);
void Nv12ToRgbaScalarCols(const YuvMatrix &m, const uint8_t *y, const uint8_t *uv, int pitch, int x0, int x1, int h, uint8_t *out, int outPitch);
