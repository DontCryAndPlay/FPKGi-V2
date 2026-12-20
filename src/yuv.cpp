#include "yuv.hpp"

#include <math.h>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace
{
int Clamp255(double v)
{
    int i = (int)floor(v + 0.5);
    return i < 0 ? 0 : i > 255 ? 255 : i;
}

// One blending step the way an 8-bit render target does it: dst +/- tex * colour, rounded and clamped.
int Blend(int dst, int tex, int colour, bool subtract)
{
    double src = tex / 255.0 * (colour / 255.0);
    return Clamp255((dst / 255.0 + (subtract ? -src : src)) * 255.0);
}

uint8_t Byte(double v)
{
    return (uint8_t)Clamp255(v * 255.0);
}
} // namespace

YuvMatrix MakeYuvMatrix(bool bt709, bool fullRange)
{
    YuvMatrix m;
    // Kr/Kb of BT.709 and BT.601; limited range stretches 16..235 (luma) and 16..240 (chroma).
    double kr = bt709 ? 0.2126 : 0.299, kb = bt709 ? 0.0722 : 0.114, kg = 1 - kr - kb;
    double cs = fullRange ? 1.0 : 255.0 / 224.0;
    m.ky = fullRange ? 1.0 : 255.0 / 219.0;
    m.yoff = fullRange ? 0.0 : 16.0 / 255.0;
    m.kv[0] = 2 * (1 - kr) * cs;
    m.ku[1] = -2 * (1 - kb) * kb / kg * cs;
    m.kv[1] = -2 * (1 - kr) * kr / kg * cs;
    m.ku[2] = 2 * (1 - kb) * cs;
    return m;
}

void YuvToRgb(const YuvMatrix &m, int y, int u, int v, int rgb[3])
{
    double yy = m.ky * (y / 255.0 - m.yoff), uu = u / 255.0 - 0.5, vv = v / 255.0 - 0.5;
    for (int c = 0; c < 3; c++)
        rgb[c] = Clamp255((yy + m.ku[c] * uu + m.kv[c] * vv) * 255.0);
}

YuvPlan MakeYuvPlan(const YuvMatrix &m)
{
    YuvPlan p;
    double au[3], av[3], base[3];
    for (int c = 0; c < 3; c++)
    {
        au[c] = 0.5 * m.ku[c];
        av[c] = 0.5 * m.kv[c];
        base[c] = 0.5 - 0.25 * (m.ku[c] + m.kv[c]);
        p.clear[c] = Byte(base[c] > 0 ? base[c] : 0);
    }
    // Positive terms first (the sum stays below 1), then the negative ones, then a negative constant: no step
    // leaves 0..1 for any legal U/V. Factors above 1 take several passes.
    auto add = [&](YuvSource src, const double *k, bool subtract) {
        double left[3];
        for (int c = 0; c < 3; c++)
            left[c] = subtract ? (k[c] < 0 ? -k[c] : 0) : (k[c] > 0 ? k[c] : 0);
        while (left[0] > 0.5 / 255 || left[1] > 0.5 / 255 || left[2] > 0.5 / 255)
        {
            YuvPass pass;
            pass.src = src;
            pass.subtract = subtract;
            for (int c = 0; c < 3; c++)
            {
                double take = left[c] > 1 ? 1 : left[c];
                pass.c[c] = Byte(take);
                left[c] -= take;
            }
            p.chroma.push_back(pass);
        }
    };
    add(YUV_SRC_U, au, false);
    add(YUV_SRC_V, av, false);
    add(YUV_SRC_U, au, true);
    add(YUV_SRC_V, av, true);
    double negBase[3];
    for (int c = 0; c < 3; c++)
        negBase[c] = base[c] < 0 ? base[c] : 0; // subtracted: add() takes the negative factors
    add(YUV_SRC_WHITE, negBase, true);
    p.yk = Byte(0.5 * (m.ky - 1));
    p.pc = Byte(0.5 + 0.5 * m.ky * m.yoff);
    return p;
}

void YuvPlanModel(const YuvPlan &p, int y, int u, int v, int rgb[3])
{
    for (int c = 0; c < 3; c++)
    {
        int cc = p.clear[c];
        for (auto &pass : p.chroma)
        {
            int tex = pass.src == YUV_SRC_U ? u : pass.src == YUV_SRC_V ? v : 255;
            cc = Blend(cc, tex, pass.c[c], pass.subtract);
        }
        int pos = Blend(Blend(Blend(0, cc, 255, false), y, p.yk, false), 255, p.pc, true);
        int neg = Blend(Blend(p.pc, cc, 255, true), y, p.yk, true);
        int out = y;
        out = Blend(out, pos, 255, false);
        out = Blend(out, pos, 255, false);
        out = Blend(out, neg, 255, true);
        out = Blend(out, neg, 255, true);
        rgb[c] = out;
    }
}

// Columns [x0, x1) of every row (x0 even), nearest chroma, fixed point.
void Nv12ToRgbaScalarCols(const YuvMatrix &m, const uint8_t *y, const uint8_t *uv, int pitch, int x0, int x1, int h, uint8_t *out, int outPitch)
{
    const int cy = (int)lround(m.ky * 65536), yo = (int)lround(m.yoff * 255);
    int ku[3], kv[3];
    for (int c = 0; c < 3; c++)
    {
        ku[c] = (int)lround(m.ku[c] * 65536);
        kv[c] = (int)lround(m.kv[c] * 65536);
    }
    for (int row = 0; row < h; row++)
    {
        const uint8_t *ys = y + (size_t)row * pitch, *cs = uv + (size_t)(row / 2) * pitch;
        uint8_t *o = out + (size_t)row * outPitch + (size_t)x0 * 4;
        for (int x = x0; x < x1; x += 2)
        {
            int u = cs[x] - 128, v = cs[x + 1] - 128;
            int cr = kv[0] * v + 32768, cg = ku[1] * u + kv[1] * v + 32768, cb = ku[2] * u + 32768;
            for (int k = 0; k < 2 && x + k < x1; k++)
            {
                int yy = cy * (ys[x + k] - yo);
                int r = (yy + cr) >> 16, g = (yy + cg) >> 16, b = (yy + cb) >> 16;
                o[0] = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
                o[1] = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
                o[2] = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
                o[3] = 255;
                o += 4;
            }
        }
    }
}

void Nv12ToRgbaScalar(const YuvMatrix &m, const uint8_t *y, const uint8_t *uv, int pitch, int w, int h, uint8_t *out, int outPitch)
{
    Nv12ToRgbaScalarCols(m, y, uv, pitch, 0, w, h, out, outPitch);
}

#if defined(__SSE2__)
// 16 pixels per step, two rows at a time (they share the chroma row). 16-bit lanes: luma (Y - offset) << 6 times ky * 2^14 through
// pmulhw gives ky * (Y - offset) with 4 fractional bits; chroma (C - 128) << 7 times k * 2^13 gives k * C' with 4 fractional bits;
// the sum + 8 >> 4 and the saturating pack clamp to 0..255. Error against the formula: at most 2.
namespace
{
inline __m128i MulHi(__m128i a, int k)
{
    return _mm_mulhi_epi16(a, _mm_set1_epi16((short)k));
}

// One half (8 pixels) of the chroma terms of a row pair: R, G, B contributions with the rounding bias added.
struct ChromaTerms
{
    __m128i r, g, b;
};

inline ChromaTerms Chroma8(__m128i words, int kvr, int kug, int kvg, int kub)
{
    // words: u0 v0 u1 v1 u2 v2 u3 v3 (16-bit); U and V repeated for the pixel pair.
    __m128i w = _mm_slli_epi16(_mm_sub_epi16(words, _mm_set1_epi16(128)), 7);
    __m128i u = _mm_shufflehi_epi16(_mm_shufflelo_epi16(w, 0xA0), 0xA0);
    __m128i v = _mm_shufflehi_epi16(_mm_shufflelo_epi16(w, 0xF5), 0xF5);
    __m128i bias = _mm_set1_epi16(8);
    ChromaTerms t;
    t.r = _mm_add_epi16(MulHi(v, kvr), bias);
    t.g = _mm_add_epi16(_mm_add_epi16(MulHi(u, kug), MulHi(v, kvg)), bias);
    t.b = _mm_add_epi16(MulHi(u, kub), bias);
    return t;
}

inline __m128i Luma8(__m128i y16, __m128i yo, int ky)
{
    return MulHi(_mm_slli_epi16(_mm_sub_epi16(y16, yo), 6), ky);
}

inline __m128i Finish(__m128i luma, __m128i chroma)
{
    return _mm_srai_epi16(_mm_add_epi16(luma, chroma), 4);
}

// 16 luma bytes of one row with the chroma terms of its 16 pixels -> 16 RGBA pixels.
inline void Row16(const uint8_t *ys, uint8_t *o, const ChromaTerms &lo, const ChromaTerms &hi, int ky, __m128i yo)
{
    const __m128i zero = _mm_setzero_si128();
    __m128i y = _mm_loadu_si128((const __m128i *)ys);
    __m128i ylo = Luma8(_mm_unpacklo_epi8(y, zero), yo, ky), yhi = Luma8(_mm_unpackhi_epi8(y, zero), yo, ky);
    __m128i r = _mm_packus_epi16(Finish(ylo, lo.r), Finish(yhi, hi.r));
    __m128i g = _mm_packus_epi16(Finish(ylo, lo.g), Finish(yhi, hi.g));
    __m128i b = _mm_packus_epi16(Finish(ylo, lo.b), Finish(yhi, hi.b));
    __m128i a = _mm_set1_epi8((char)0xFF);
    __m128i rgLo = _mm_unpacklo_epi8(r, g), rgHi = _mm_unpackhi_epi8(r, g);
    __m128i baLo = _mm_unpacklo_epi8(b, a), baHi = _mm_unpackhi_epi8(b, a);
    _mm_storeu_si128((__m128i *)(o), _mm_unpacklo_epi16(rgLo, baLo));
    _mm_storeu_si128((__m128i *)(o + 16), _mm_unpackhi_epi16(rgLo, baLo));
    _mm_storeu_si128((__m128i *)(o + 32), _mm_unpacklo_epi16(rgHi, baHi));
    _mm_storeu_si128((__m128i *)(o + 48), _mm_unpackhi_epi16(rgHi, baHi));
}
} // namespace

void Nv12ToRgba(const YuvMatrix &m, const uint8_t *y, const uint8_t *uv, int pitch, int w, int h, uint8_t *out, int outPitch)
{
    const int ky = (int)lround(m.ky * 16384), yoff = (int)lround(m.yoff * 255);
    const int kvr = (int)lround(m.kv[0] * 8192), kug = (int)lround(m.ku[1] * 8192), kvg = (int)lround(m.kv[1] * 8192),
              kub = (int)lround(m.ku[2] * 8192);
    const __m128i yo = _mm_set1_epi16((short)yoff), zero = _mm_setzero_si128();
    const int wide = w & ~15;
    for (int row = 0; row < h; row += 2)
    {
        const uint8_t *cs = uv + (size_t)(row / 2) * pitch;
        bool second = row + 1 < h;
        for (int x = 0; x < wide; x += 16)
        {
            __m128i c = _mm_loadu_si128((const __m128i *)(cs + x));
            ChromaTerms lo = Chroma8(_mm_unpacklo_epi8(c, zero), kvr, kug, kvg, kub);
            ChromaTerms hi = Chroma8(_mm_unpackhi_epi8(c, zero), kvr, kug, kvg, kub);
            Row16(y + (size_t)row * pitch + x, out + (size_t)row * outPitch + (size_t)x * 4, lo, hi, ky, yo);
            if (second)
                Row16(y + (size_t)(row + 1) * pitch + x, out + (size_t)(row + 1) * outPitch + (size_t)x * 4, lo, hi, ky, yo);
        }
    }
    if (wide < w)
    {
        // The last columns (width not a multiple of 16), one pixel pair at a time, the scalar way.
        Nv12ToRgbaScalarCols(m, y, uv, pitch, wide, w, h, out, outPitch);
    }
}
#else
void Nv12ToRgba(const YuvMatrix &m, const uint8_t *y, const uint8_t *uv, int pitch, int w, int h, uint8_t *out, int outPitch)
{
    Nv12ToRgbaScalar(m, y, uv, pitch, w, h, out, outPitch);
}
#endif
