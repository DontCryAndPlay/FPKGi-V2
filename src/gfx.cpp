#include "gfx.hpp"
#include "log.hpp"
#include "render.hpp"
#include "util.hpp"

#include <stdio.h>
#include <vector>
#include <map>


#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STB_TRUETYPE_IMPLEMENTATION
#ifdef HOST_SMOKE
#include "stb_image.h"
#include "stb_truetype.h"
#else
#include <stb/stb_image.h>
#include <stb/stb_truetype.h>
#endif

SDL_Surface *DecodeImage(const void *data, size_t length, std::string *error)
{
    if (!data || length == 0)
    {
        if (error)
            *error = "no data";
        return nullptr;
    }
    int w = 0, h = 0, channels = 0;
    unsigned char *rgba = stbi_load_from_memory((const stbi_uc *)data, (int)length, &w, &h, &channels, 4);
    if (!rgba)
    {
        if (error)
            *error = stbi_failure_reason() ? stbi_failure_reason() : "decode failed";
        return nullptr;
    }
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (surf)
    {
        for (int y = 0; y < h; y++)
        {
            const unsigned char *src = rgba + (size_t)y * w * 4;
            uint32_t *dst = (uint32_t *)((uint8_t *)surf->pixels + y * surf->pitch);
            for (int x = 0; x < w; x++)
                dst[x] = ((uint32_t)src[4 * x + 3] << 24) | ((uint32_t)src[4 * x] << 16) | ((uint32_t)src[4 * x + 1] << 8) | src[4 * x + 2];
        }
    }
    else if (error)
        *error = SDL_GetError();
    stbi_image_free(rgba);
    return surf;
}


void FillRect(SDL_Renderer *r, int x, int y, int w, int h, Rgba c)
{
    if (w <= 0 || h <= 0)
        return;
    RSetRenderDrawBlendMode(r, c.a == 255 ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
    RSetRenderDrawColor(r, c.r, c.g, c.b, c.a);
    SDL_Rect rect = {x, y, w, h};
    RRenderFillRect(r, &rect);
}

void OutlineRect(SDL_Renderer *r, int x, int y, int w, int h, Rgba c, int t)
{
    FillRect(r, x, y, w, t, c);
    FillRect(r, x, y + h - t, w, t, c);
    FillRect(r, x, y + t, t, h - 2 * t, c);
    FillRect(r, x + w - t, y + t, t, h - 2 * t, c);
}

uint32_t NextCodepoint(const std::string &s, size_t &i)
{
    unsigned char c = (unsigned char)s[i++];
    if (c < 0x80)
        return c;
    int extra;
    uint32_t cp;
    if ((c & 0xE0) == 0xC0)
    {
        extra = 1;
        cp = c & 0x1F;
    }
    else if ((c & 0xF0) == 0xE0)
    {
        extra = 2;
        cp = c & 0x0F;
    }
    else if ((c & 0xF8) == 0xF0)
    {
        extra = 3;
        cp = c & 0x07;
    }
    else
        return 0xFFFD;
    for (int k = 0; k < extra; k++)
    {
        if (i >= s.size() || ((unsigned char)s[i] & 0xC0) != 0x80)
            return 0xFFFD;
        cp = (cp << 6) | ((unsigned char)s[i++] & 0x3F);
    }
    return cp;
}

// Text is rasterised with stb_truetype. SceFreeType was dropped: the toolchain's proto-include.h
// declares its own FT_FaceRec/FT_GlyphSlotRec layouts, and on console the first UI text hung
// (metrics/bitmap fields read from the wrong offsets).
static int s_glyphTrace = 12; // first glyphs created are logged step by step

static stbtt_fontinfo *InitFontInfo(const unsigned char *data, size_t size, const char *what)
{
    if (!data || size < 12)
    {
        LogFmt(LOG_CRIT, "Font %s: no data", what);
        return nullptr;
    }
    int offset = stbtt_GetFontOffsetForIndex(data, 0);
    stbtt_fontinfo *info = new stbtt_fontinfo();
    if (offset < 0 || !stbtt_InitFont(info, data, offset))
    {
        LogFmt(LOG_CRIT, "Font %s: stbtt_InitFont failed (%zu bytes, offset %d)", what, size, offset);
        delete info;
        return nullptr;
    }
    LogFmt(LOG_INFO, "Font %s: %zu bytes, %d glyphs (stb_truetype)", what, size, info->numGlyphs);
    return info;
}

static std::string *ReadFontFile(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return nullptr;
    std::string *data = new std::string();
    char buf[16 * 1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
        data->append(buf, n);
    fclose(f);
    return data;
}

bool Font::Load(const char *path)
{
    std::string *data = ReadFontFile(path); // kept for the font's lifetime
    if (!data)
    {
        LogFmt(LOG_CRIT, "Font %s: can't open", path);
        return false;
    }
    return LoadMemory(*data);
}

bool Font::LoadFallback(const char *path)
{
    std::string *data = ReadFontFile(path);
    if (!data)
    {
        LogFmt(LOG_WARN, "Fallback font %s: can't open", path);
        return false;
    }
    return LoadFallbackMemory(*data);
}

bool Font::LoadMemory(const std::string &data)
{
    stbtt_fontinfo *info = InitFontInfo((const unsigned char *)data.data(), data.size(), "main");
    if (!info)
        return false;
    m_face = info;
    return true;
}

bool Font::LoadFallbackMemory(const std::string &data)
{
    stbtt_fontinfo *info = InitFontInfo((const unsigned char *)data.data(), data.size(), "fallback");
    if (!info)
        return false;
    m_fallback = info;
    return true;
}

void Font::SetExtraMemory(const std::string &data)
{
    if (m_extra)
    {
        delete (stbtt_fontinfo *)m_extra;
        m_extra = nullptr;
    }
    if (!data.empty())
        m_extra = InitFontInfo((const unsigned char *)data.data(), data.size(), "extra (CJK)");
    for (auto &g : m_glyphs)
        if (g.second.texture)
            RDestroyTexture(g.second.texture);
    m_glyphs.clear();
}

void Font::SelectSize(void *, int)
{
}

// Same pixel size meaning as FT_Set_Pixel_Sizes(face, 0, size): the em square is size pixels.
static float ScaleFor(const stbtt_fontinfo *info, int size)
{
    return stbtt_ScaleForMappingEmToPixels(info, (float)size);
}

const Font::SizeInfo &Font::GetSize(int size)
{
    auto it = m_sizes.find(size);
    if (it != m_sizes.end())
        return it->second;
    SizeInfo info;
    if (m_face)
    {
        const stbtt_fontinfo *f = (const stbtt_fontinfo *)m_face;
        int ascent = 0, descent = 0, lineGap = 0;
        stbtt_GetFontVMetrics(f, &ascent, &descent, &lineGap);
        float scale = ScaleFor(f, size);
        info.ascender = (int)(ascent * scale + 0.5f);
        info.height = (int)((ascent - descent + lineGap) * scale + 0.5f);
    }
    if (info.height <= 0 || info.height > size * 4)
        info.height = size * 4 / 3;
    if (info.ascender <= 0 || info.ascender > size * 2)
        info.ascender = size;
    return m_sizes[size] = info;
}

int Font::LineHeight(int size)
{
    return GetSize(size).height;
}

const Font::Glyph &Font::GetGlyph(uint32_t cp, int size)
{
    uint64_t key = ((uint64_t)size << 32) | cp;
    auto it = m_glyphs.find(key);
    if (it != m_glyphs.end())
        return it->second;

    bool trace = s_glyphTrace > 0;
    if (trace)
        s_glyphTrace--;
    Glyph g;
    const stbtt_fontinfo *face = (const stbtt_fontinfo *)m_face;
    if (face && size > 0 && size <= 400)
    {
        int index = stbtt_FindGlyphIndex(face, (int)cp);
        if (index == 0 && m_extra)
        {
            int alt = stbtt_FindGlyphIndex((const stbtt_fontinfo *)m_extra, (int)cp);
            if (alt != 0)
            {
                face = (const stbtt_fontinfo *)m_extra;
                index = alt;
            }
        }
        if (index == 0 && m_fallback)
        {
            int alt = stbtt_FindGlyphIndex((const stbtt_fontinfo *)m_fallback, (int)cp);
            if (alt != 0)
            {
                face = (const stbtt_fontinfo *)m_fallback;
                index = alt;
            }
        }
        if (index == 0 && cp != '?')
            index = stbtt_FindGlyphIndex(face, '?');
        float scale = ScaleFor(face, size);
        int advance = 0, lsb = 0;
        stbtt_GetGlyphHMetrics(face, index, &advance, &lsb);
        g.advance = (int)(advance * scale + 0.5f);
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        stbtt_GetGlyphBitmapBox(face, index, scale, scale, &x0, &y0, &x1, &y1);
        g.left = x0;
        g.top = -y0;
        g.w = x1 - x0;
        g.h = y1 - y0;
        if (trace)
            LogFmt(LOG_DEBUG, "Glyph U+%04X size %d: index %d, %dx%d, advance %d", cp, size, index, g.w, g.h, g.advance);
        if (g.w > 0 && g.h > 0 && g.w <= 1024 && g.h <= 1024 && m_renderer)
        {
            std::vector<unsigned char> bitmap((size_t)g.w * g.h);
            stbtt_MakeGlyphBitmap(face, bitmap.data(), g.w, g.h, g.w, scale, scale, index);
            // White with the glyph's coverage as alpha: the same bits in ARGB and ABGR, so with the GPU renderer the surface is made in its texture
            // format (ABGR8888) and the per-glyph format conversion on the UI thread goes away.
            SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, g.w, g.h, 32, RenderGpuActive() ? SDL_PIXELFORMAT_ABGR8888 : SDL_PIXELFORMAT_ARGB8888);
            if (surf)
            {
                for (int y = 0; y < g.h; y++)
                {
                    const unsigned char *srcRow = bitmap.data() + (size_t)y * g.w;
                    uint32_t *dst = (uint32_t *)((uint8_t *)surf->pixels + y * surf->pitch);
                    for (int x = 0; x < g.w; x++)
                        dst[x] = ((uint32_t)srcRow[x] << 24) | 0x00FFFFFF;
                }
                g.texture = RCreateTextureFromSurface(m_renderer, surf);
                if (g.texture)
                    RSetTextureBlendMode(g.texture, SDL_BLENDMODE_BLEND);
                SDL_FreeSurface(surf);
            }
            if (trace)
                LogFmt(LOG_DEBUG, "Glyph U+%04X: texture %p", cp, (void *)g.texture);
        }
        else
        {
            g.w = g.h = 0;
        }
    }
    return m_glyphs[key] = g;
}

int Font::Measure(const std::string &text, int size)
{
    int width = 0;
    size_t i = 0;
    while (i < text.size())
    {
        uint32_t cp = NextCodepoint(text, i);
        width += GetGlyph(cp, size).advance;
    }
    return width;
}

std::string Font::Ellipsize(const std::string &text, int size, int maxWidth)
{
    if (maxWidth <= 0 || Measure(text, size) <= maxWidth)
        return text;
    int dots = Measure("...", size);
    int width = 0;
    size_t i = 0, cut = 0;
    while (i < text.size())
    {
        size_t start = i;
        uint32_t cp = NextCodepoint(text, i);
        int adv = GetGlyph(cp, size).advance;
        if (width + adv + dots > maxWidth)
        {
            cut = start;
            break;
        }
        width += adv;
        cut = i;
    }
    return text.substr(0, cut) + "...";
}

int Font::Draw(SDL_Renderer *r, int x, int y, const std::string &text, int size, Rgba color, int maxWidth)
{
    const std::string &s = maxWidth > 0 ? Ellipsize(text, size, maxWidth) : text;
    const SizeInfo &info = GetSize(size);
    int baseline = y + info.ascender;
    int penX = x;
    size_t i = 0;
    while (i < s.size())
    {
        uint32_t cp = NextCodepoint(s, i);
        const Glyph &g = GetGlyph(cp, size);
        if (g.texture)
        {
            RSetTextureColorMod(g.texture, color.r, color.g, color.b);
            RSetTextureAlphaMod(g.texture, color.a);
            SDL_Rect dst = {penX + g.left, baseline - g.top, g.w, g.h};
            RRenderCopy(r, g.texture, nullptr, &dst);
        }
        penX += g.advance;
    }
    return penX - x;
}

int Font::DrawRight(SDL_Renderer *r, int rightX, int y, const std::string &text, int size, Rgba color)
{
    int w = Measure(text, size);
    return Draw(r, rightX - w, y, text, size, color);
}

int Font::DrawCentered(SDL_Renderer *r, int centerX, int y, const std::string &text, int size, Rgba color)
{
    int w = Measure(text, size);
    return Draw(r, centerX - w / 2, y, text, size, color);
}

// Anti-aliased shapes: white textures with coverage in alpha (signed distance, 1 px ramp), cached
// per renderer and geometry, tinted with colour/alpha mod when drawn.
static float Clamp01(float v)
{
    return v < 0 ? 0 : v > 1 ? 1 : v;
}

typedef float (*ShapeSdf)(float x, float y, float size, float param);

static SDL_Texture *ShapeTexture(SDL_Renderer *r, int kind, int w, int h, float param, ShapeSdf sdf)
{
    struct Key
    {
        SDL_Renderer *r;
        int kind, w, h;
        float param;
        bool operator<(const Key &o) const
        {
            if (r != o.r)
                return r < o.r;
            if (kind != o.kind)
                return kind < o.kind;
            if (w != o.w)
                return w < o.w;
            if (h != o.h)
                return h < o.h;
            return param < o.param;
        }
    };
    static std::map<Key, SDL_Texture *> cache; // UI/splash thread only
    Key key = {r, kind, w, h, param};
    auto it = cache.find(key);
    if (it != cache.end())
        return it->second;
    SDL_Texture *tex = nullptr;
    SDL_Surface *surf = w > 0 && h > 0 ? SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888) : nullptr;
    if (surf)
    {
        for (int y = 0; y < h; y++)
        {
            uint32_t *row = (uint32_t *)((uint8_t *)surf->pixels + y * surf->pitch);
            for (int x = 0; x < w; x++)
            {
                float cov = Clamp01(0.5f - sdf(x + 0.5f - w / 2.0f, y + 0.5f - h / 2.0f, (float)w, param));
                row[x] = ((uint32_t)(cov * 255.0f + 0.5f) << 24) | 0x00FFFFFF;
            }
        }
        tex = RCreateTextureFromSurface(r, surf);
        if (tex)
            RSetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        SDL_FreeSurface(surf);
    }
    cache[key] = tex;
    return tex;
}

static void DrawTinted(SDL_Renderer *r, SDL_Texture *tex, const SDL_Rect *src, const SDL_Rect *dst, Rgba c)
{
    if (!tex)
        return;
    RSetTextureColorMod(tex, c.r, c.g, c.b);
    RSetTextureAlphaMod(tex, c.a);
    RRenderCopy(r, tex, src, dst);
}

// Disc (param 0) or ring of thickness param, diameter = texture size.
static float SdfCircle(float x, float y, float size, float thick)
{
    float d = SDL_sqrtf(x * x + y * y), rad = size / 2.0f;
    float outer = d - rad;
    return thick <= 0 ? outer : (outer > rad - thick - d ? outer : rad - thick - d);
}

void FillRoundRect(SDL_Renderer *r, int x, int y, int w, int h, int rad, Rgba c)
{
    if (w <= 0 || h <= 0)
        return;
    if (rad * 2 > h)
        rad = h / 2;
    if (rad * 2 > w)
        rad = w / 2;
    if (rad <= 1)
    {
        FillRect(r, x, y, w, h, c);
        return;
    }
    SDL_Texture *tex = ShapeTexture(r, 1, rad * 2, rad * 2, 0, SdfCircle);
    SDL_Rect q[4][2] = {{{0, 0, rad, rad}, {x, y, rad, rad}},
                        {{rad, 0, rad, rad}, {x + w - rad, y, rad, rad}},
                        {{0, rad, rad, rad}, {x, y + h - rad, rad, rad}},
                        {{rad, rad, rad, rad}, {x + w - rad, y + h - rad, rad, rad}}};
    for (auto &pair : q)
        DrawTinted(r, tex, &pair[0], &pair[1], c);
    FillRect(r, x + rad, y, w - 2 * rad, h, c);
    FillRect(r, x, y + rad, rad, h - 2 * rad, c);
    FillRect(r, x + w - rad, y + rad, rad, h - 2 * rad, c);
}

void OutlineRoundRect(SDL_Renderer *r, int x, int y, int w, int h, int rad, Rgba c, int t)
{
    if (w <= 0 || h <= 0)
        return;
    if (rad * 2 > h)
        rad = h / 2;
    if (rad * 2 > w)
        rad = w / 2;
    if (rad < t || rad <= 1)
    {
        OutlineRect(r, x, y, w, h, c, t);
        return;
    }
    SDL_Texture *tex = ShapeTexture(r, 2, rad * 2, rad * 2, (float)t, SdfCircle);
    SDL_Rect q[4][2] = {{{0, 0, rad, rad}, {x, y, rad, rad}},
                        {{rad, 0, rad, rad}, {x + w - rad, y, rad, rad}},
                        {{0, rad, rad, rad}, {x, y + h - rad, rad, rad}},
                        {{rad, rad, rad, rad}, {x + w - rad, y + h - rad, rad, rad}}};
    for (auto &pair : q)
        DrawTinted(r, tex, &pair[0], &pair[1], c);
    FillRect(r, x + rad, y, w - 2 * rad, t, c);
    FillRect(r, x + rad, y + h - t, w - 2 * rad, t, c);
    FillRect(r, x, y + rad, t, h - 2 * rad, c);
    FillRect(r, x + w - t, y + rad, t, h - 2 * rad, c);
}

void FillCircle(SDL_Renderer *r, int cx, int cy, int radius, Rgba c)
{
    SDL_Texture *tex = ShapeTexture(r, 1, radius * 2, radius * 2, 0, SdfCircle);
    SDL_Rect dst = {cx - radius, cy - radius, radius * 2, radius * 2};
    DrawTinted(r, tex, nullptr, &dst, c);
}

static float SdfSegment(float px, float py, float ax, float ay, float bx, float by)
{
    float pax = px - ax, pay = py - ay, bax = bx - ax, bay = by - ay;
    float h = Clamp01((pax * bax + pay * bay) / (bax * bax + bay * bay));
    float dx = pax - bax * h, dy = pay - bay * h;
    return SDL_sqrtf(dx * dx + dy * dy);
}

// PlayStation button symbols, size = box, stroke = 0.11 of it.
static float SdfPadCross(float x, float y, float s, float)
{
    float a = 0.29f * s;
    float d1 = SdfSegment(x, y, -a, -a, a, a), d2 = SdfSegment(x, y, a, -a, -a, a);
    return (d1 < d2 ? d1 : d2) - 0.055f * s;
}

static float SdfPadCircle(float x, float y, float s, float)
{
    return SDL_fabsf(SDL_sqrtf(x * x + y * y) - 0.33f * s) - 0.055f * s;
}

static float SdfPadSquare(float x, float y, float s, float)
{
    float b = 0.30f * s, rr = 0.04f * s;
    float dx = SDL_fabsf(x) - (b - rr), dy = SDL_fabsf(y) - (b - rr);
    float ox = dx > 0 ? dx : 0, oy = dy > 0 ? dy : 0;
    float outside = SDL_sqrtf(ox * ox + oy * oy) + (dx > dy ? (dx < 0 ? dx : 0) : (dy < 0 ? dy : 0)) - rr;
    return SDL_fabsf(outside) - 0.05f * s;
}

static float SdfPadTriangle(float x, float y, float s, float)
{
    float tx = 0, ty = -0.33f * s, lx = -0.36f * s, ly = 0.27f * s, rx = 0.36f * s, ry = 0.27f * s;
    float d = SdfSegment(x, y, tx, ty, lx, ly);
    float d2 = SdfSegment(x, y, lx, ly, rx, ry), d3 = SdfSegment(x, y, rx, ry, tx, ty);
    d = d2 < d ? d2 : d;
    d = d3 < d ? d3 : d;
    return d - 0.05f * s;
}

void DrawPadSymbol(SDL_Renderer *r, int cx, int cy, int kind, int size, Rgba c)
{
    static const ShapeSdf sdfs[] = {SdfPadCross, SdfPadCircle, SdfPadSquare, SdfPadTriangle};
    if (kind < 0 || kind > 3 || size < 4)
        return;
    SDL_Texture *tex = ShapeTexture(r, 10 + kind, size, size, 0, sdfs[kind]);
    SDL_Rect dst = {cx - size / 2, cy - size / 2, size, size};
    DrawTinted(r, tex, nullptr, &dst, c);
}

SDL_Surface *ScaleSurface(SDL_Surface *srcAny, int dw, int dh)
{
    if (!srcAny || dw <= 0 || dh <= 0)
        return nullptr;
    SDL_Surface *src = SDL_ConvertSurfaceFormat(srcAny, SDL_PIXELFORMAT_ARGB8888, 0);
    if (!src)
        return nullptr;
    SDL_Surface *dst = SDL_CreateRGBSurfaceWithFormat(0, dw, dh, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!dst)
    {
        SDL_FreeSurface(src);
        return nullptr;
    }

    const int sw = src->w, sh = src->h;
    for (int dy = 0; dy < dh; dy++)
    {
        int y0 = (int)((int64_t)dy * sh / dh);
        int y1 = (int)((int64_t)(dy + 1) * sh / dh);
        if (y1 <= y0)
            y1 = y0 + 1;
        if (y1 > sh)
            y1 = sh;
        uint32_t *out = (uint32_t *)((uint8_t *)dst->pixels + dy * dst->pitch);
        for (int dx = 0; dx < dw; dx++)
        {
            int x0 = (int)((int64_t)dx * sw / dw);
            int x1 = (int)((int64_t)(dx + 1) * sw / dw);
            if (x1 <= x0)
                x1 = x0 + 1;
            if (x1 > sw)
                x1 = sw;
            uint32_t a = 0, rr = 0, gg = 0, bb = 0, n = 0;
            for (int y = y0; y < y1; y++)
            {
                const uint32_t *row = (const uint32_t *)((const uint8_t *)src->pixels + y * src->pitch);
                for (int x = x0; x < x1; x++)
                {
                    uint32_t p = row[x];
                    a += p >> 24;
                    rr += (p >> 16) & 0xFF;
                    gg += (p >> 8) & 0xFF;
                    bb += p & 0xFF;
                    n++;
                }
            }
            if (n == 0)
                n = 1;
            out[dx] = ((a / n) << 24) | ((rr / n) << 16) | ((gg / n) << 8) | (bb / n);
        }
    }
    SDL_FreeSurface(src);
    return dst;
}

SDL_Surface *ScaleSurfaceFit(SDL_Surface *src, int maxW, int maxH)
{
    if (!src || src->w <= 0 || src->h <= 0)
        return nullptr;
    double scale = (double)maxW / src->w;
    if (src->h * scale > maxH)
        scale = (double)maxH / src->h;
    int w = (int)(src->w * scale + 0.5), h = (int)(src->h * scale + 0.5);
    if (w < 1)
        w = 1;
    if (h < 1)
        h = 1;
    return ScaleSurface(src, w, h);
}

static const int kSpinnerFrames = 30;

static SDL_Texture *SpinnerFrame(SDL_Renderer *r, int size, int frame)
{
    struct Key
    {
        SDL_Renderer *r;
        int size, frame;
        bool operator<(const Key &o) const
        {
            return r != o.r ? r < o.r : size != o.size ? size < o.size : frame < o.frame;
        }
    };
    static std::map<Key, SDL_Texture *> cache; // drawing threads only (UI / splash, same thread)
    Key key = {r, size, frame};
    auto it = cache.find(key);
    if (it != cache.end())
        return it->second;

    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, size, size, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_Texture *tex = nullptr;
    if (surf)
    {
        const double pi = 3.14159265358979;
        double c = (size - 1) / 2.0, outer = size / 2.0 - 0.5, thick = size > 40 ? size / 9.0 : size / 7.0;
        double inner = outer - thick;
        double head = 2 * pi * frame / kSpinnerFrames; // clockwise from 12 o'clock
        const double sweep = 1.5 * pi;               // 270 degree arc
        for (int y = 0; y < size; y++)
        {
            uint32_t *row = (uint32_t *)((uint8_t *)surf->pixels + y * surf->pitch);
            for (int x = 0; x < size; x++)
            {
                // 4x4 supersampling: smooth ring edges and a smooth head.
                double a = 0;
                for (int sy = 0; sy < 4; sy++)
                    for (int sx = 0; sx < 4; sx++)
                    {
                        double dx = x - c + (sx - 1.5) / 4.0, dy = y - c + (sy - 1.5) / 4.0;
                        double d = SDL_sqrt(dx * dx + dy * dy);
                        if (d < inner || d > outer)
                            continue;
                        double ang = SDL_atan2(dx, -dy); // 0 at 12 o'clock, clockwise
                        double behind = head - ang;      // how far this point trails the head
                        while (behind < 0)
                            behind += 2 * pi;
                        while (behind >= 2 * pi)
                            behind -= 2 * pi;
                        if (behind <= sweep)
                            a += 1.0 - behind / sweep;
                    }
                a /= 16.0;
                row[x] = ((uint32_t)(a * 255.0 + 0.5) << 24) | 0x00FFFFFF;
            }
        }
        tex = RCreateTextureFromSurface(r, surf);
        if (tex)
            RSetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        SDL_FreeSurface(surf);
    }
    cache[key] = tex;
    return tex;
}

void DrawSpinner(SDL_Renderer *r, int cx, int cy, int size, Rgba color)
{
    if (size < 8)
        return;
    int frame = (int)((NowMs() % 1000) * kSpinnerFrames / 1000); // not SDL_GetTicks: it barely advances on the PS4 port
    SDL_Texture *tex = SpinnerFrame(r, size, frame);
    if (!tex)
        return;
    RSetTextureColorMod(tex, color.r, color.g, color.b);
    RSetTextureAlphaMod(tex, color.a);
    SDL_Rect dst = {cx - size / 2, cy - size / 2, size, size};
    RRenderCopy(r, tex, nullptr, &dst);
}
