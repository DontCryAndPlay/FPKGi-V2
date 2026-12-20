#pragma once

#include <stdint.h>
#include <string>
#include <unordered_map>
#include <SDL2/SDL.h>

struct Rgba
{
    uint8_t r, g, b, a;
};

static inline Rgba RGBA(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255)
{
    Rgba c = {r, g, b, a};
    return c;
}

void FillRect(SDL_Renderer *r, int x, int y, int w, int h, Rgba c);
void OutlineRect(SDL_Renderer *r, int x, int y, int w, int h, Rgba c, int thickness = 2);

// TrueType text (stb_truetype) with a per-(size, codepoint) glyph texture cache.
class Font
{
public:
    bool Load(const char *path);
    // Second face for code points the main one lacks (PS button glyphs from DejaVu Sans).
    bool LoadFallback(const char *path);
    // From memory (the buffer must outlive the font): assets are preloaded before the jailbreak.
    bool LoadMemory(const std::string &data);
    bool LoadFallbackMemory(const std::string &data);
    // Extra face tried after the main one (CJK for ja/ko/zh); "" removes it. Clears the glyph cache.
    void SetExtraMemory(const std::string &data);
    // y is the top of the line box. Returns the drawn width. maxWidth > 0 ellipsizes.
    int Draw(SDL_Renderer *r, int x, int y, const std::string &text, int size, Rgba color, int maxWidth = 0);
    int DrawRight(SDL_Renderer *r, int rightX, int y, const std::string &text, int size, Rgba color);
    int DrawCentered(SDL_Renderer *r, int centerX, int y, const std::string &text, int size, Rgba color);
    int Measure(const std::string &text, int size);
    int LineHeight(int size);
    std::string Ellipsize(const std::string &text, int size, int maxWidth);
    void SetRenderer(SDL_Renderer *r) { m_renderer = r; }

private:
    struct Glyph
    {
        SDL_Texture *texture = nullptr;
        int w = 0, h = 0, left = 0, top = 0, advance = 0;
    };
    struct SizeInfo
    {
        int ascender = 0;
        int height = 0;
    };

    const Glyph &GetGlyph(uint32_t cp, int size);
    const SizeInfo &GetSize(int size);
    void SelectSize(void *face, int size);

    void *m_face = nullptr;     // stbtt_fontinfo
    void *m_fallback = nullptr; // stbtt_fontinfo
    void *m_extra = nullptr;    // stbtt_fontinfo (CJK)
    SDL_Renderer *m_renderer = nullptr;
    std::unordered_map<uint64_t, Glyph> m_glyphs;
    std::unordered_map<int, SizeInfo> m_sizes;
};

// Decodes one UTF-8 code point from s at i (advancing i). Invalid bytes give U+FFFD.
uint32_t NextCodepoint(const std::string &s, size_t &i);

// Area-average downscale (or plain stretch when growing) of any surface to an ARGB8888 one
// of exactly w x h. The caller frees the result.
SDL_Surface *ScaleSurface(SDL_Surface *src, int w, int h);
// PNG/JPEG/BMP from memory (stb_image) as an ARGB8888 surface; the toolchain's SDL2_image is
// built without PNG/JPEG support. Thread-safe. nullptr on failure (reason in *error if given).
SDL_Surface *DecodeImage(const void *data, size_t length, std::string *error = nullptr);

void FillRoundRect(SDL_Renderer *r, int x, int y, int w, int h, int radius, Rgba c); // anti-aliased corners
void FillCircle(SDL_Renderer *r, int cx, int cy, int radius, Rgba c);                // anti-aliased
// PlayStation symbol, anti-aliased: kind 0 cross, 1 circle, 2 square, 3 triangle; size = box in px.
void DrawPadSymbol(SDL_Renderer *r, int cx, int cy, int kind, int size, Rgba c);
void OutlineRoundRect(SDL_Renderer *r, int x, int y, int w, int h, int radius, Rgba c, int thickness = 2);

// Fits src inside maxW x maxH keeping the aspect ratio.
SDL_Surface *ScaleSurfaceFit(SDL_Surface *src, int maxW, int maxH);

// PS4-style busy indicator: an arc fading towards its tail, one turn per second. The 30 rotation
// frames per size are rendered once (pixels, no SDL_RenderCopyEx) and cached as textures.
void DrawSpinner(SDL_Renderer *r, int cx, int cy, int size, Rgba color);
