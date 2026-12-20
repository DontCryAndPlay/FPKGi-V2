#include "render.hpp"
#include "gl_api.hpp"
#include "download.hpp"
#include "log.hpp"
#include "gnm_tex.hpp"
#include "gnm_video.hpp"
#include "streamcopy.hpp"
#include "yuv.hpp"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <set>
#include <vector>
#ifdef __ORBIS__
#include <orbis/libkernel.h>
#else
#include <time.h>
#endif
#include <unistd.h>

GlApi gl;

namespace
{
#include "gpu_shaders.inc"

uint64_t NowUs()
{
#ifdef __ORBIS__
    return sceKernelGetProcessTime();
#else
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + ts.tv_nsec / 1000;
#endif
}

// A GPU texture behind an SDL_Texture pointer. SDL's own textures start with a pointer to its
// texture magic, never with this value.
const uint32_t kMagic = 0x58544750; // "PGTX"
struct GpuTex
{
    uint32_t magic = kMagic;
    GLuint id = 0;          // GL texture (the page's, for atlas entries)
    int w = 0, h = 0;       // size in pixels
    int ox = 0, oy = 0;     // origin inside the GL texture
    int texW = 0, texH = 0; // GL texture size
    int page = -1;          // atlas page, -1 = own GL texture
    Uint32 format = SDL_PIXELFORMAT_ABGR8888;
    SDL_BlendMode blend = SDL_BLENDMODE_NONE;
    Uint8 r = 255, g = 255, b = 255, a = 255;
};

// Textures with their own GL texture (not atlas entries), for the inventory log.
std::set<GpuTex *> s_live;

// Atlas pages for small textures: shelves, reset when the last entry on a page goes.
const int kPage = 1024, kAtlasMax = 128, kMaxPages = 16;
struct Page
{
    GLuint id = 0;
    int x = 0, shelfY = 0, shelfH = 0, live = 0;
};
std::vector<Page> s_pages;

struct Program
{
    GLuint id = 0;
    GLint pos = -1, uv = -1, color = -1;
    GLint mvp = -1, base = -1, vert = -1, tex = -1, at = -1;
};
Program s_generic, s_blit;

struct Vertex
{
    float x, y, u, v;
    uint8_t c[4];
};
const int kMaxQuads = 4096;
Vertex s_verts[kMaxQuads * 4];
GLushort s_indices[kMaxQuads * 6];
int s_quads = 0;
GLuint s_batchTex = 0;
bool s_batchBlend = false;

// GL state as last set (0 / -1 = unknown).
GLuint s_boundTex = 0;
int s_blendOn = -1;
GLuint s_usedProgram = 0;

SDL_Renderer *s_gpuR = nullptr;
void *(*s_procResolver)(const char *) = nullptr; // eglGetProcAddress (RenderSetProcResolver)
int s_width = 0, s_height = 0;
GpuTex *s_white = nullptr; // 4x4 white block on page 0: solid fills batch with atlas entries
Uint8 s_drawR = 0, s_drawG = 0, s_drawB = 0, s_drawA = 255;
SDL_BlendMode s_drawBlend = SDL_BLENDMODE_NONE;

GLuint s_frameTex = 0; // M1 path
uint64_t s_texBytes = 0;
bool s_oomLogged = false;

// Per-frame counters, logged every 10 s.
uint64_t s_statFrames = 0, s_statDraws = 0, s_statQuads = 0, s_statUploads = 0, s_statUploadBytes = 0, s_statUploadUs = 0,
         s_statFlushUs = 0, s_statSwapUs = 0, s_statSince = 0;

bool IsGpu(SDL_Texture *t)
{
    return s_gpuR && t && ((GpuTex *)t)->magic == kMagic;
}

void BindTexture(GLuint id)
{
    if (s_boundTex != id)
    {
        gl.glBindTexture(GL_TEXTURE_2D, id);
        s_boundTex = id;
    }
}

void UseProgram(const Program &p)
{
    if (s_usedProgram != p.id)
    {
        gl.glUseProgram(p.id);
        s_usedProgram = p.id;
    }
}

void Flush()
{
    if (!s_quads)
        return;
    uint64_t t0 = NowUs();
    const Program &g = s_generic;
    UseProgram(g);
    BindTexture(s_batchTex);
    int blend = s_batchBlend ? 1 : 0;
    if (s_blendOn != blend)
    {
        if (blend)
            gl.glEnable(GL_BLEND);
        else
            gl.glDisable(GL_BLEND);
        s_blendOn = blend;
    }
    // Enabled per draw: the blit program (M1) may share these attribute locations.
    gl.glEnableVertexAttribArray(g.pos);
    gl.glEnableVertexAttribArray(g.uv);
    gl.glEnableVertexAttribArray(g.color);
    gl.glVertexAttribPointer(g.pos, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), &s_verts[0].x);
    gl.glVertexAttribPointer(g.uv, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), &s_verts[0].u);
    gl.glVertexAttribPointer(g.color, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), &s_verts[0].c[0]);
    gl.glDrawElements(GL_TRIANGLES, s_quads * 6, GL_UNSIGNED_SHORT, s_indices);
    s_statDraws++;
    s_statQuads += s_quads;
    s_quads = 0;
    s_statFlushUs += NowUs() - t0;
}

void AddQuad(GLuint tex, bool blend, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, Uint8 r,
             Uint8 g, Uint8 b, Uint8 a)
{
    if (s_quads && (tex != s_batchTex || blend != s_batchBlend))
        Flush();
    if (s_quads == kMaxQuads)
        Flush();
    s_batchTex = tex;
    s_batchBlend = blend;
    Vertex *v = s_verts + s_quads * 4;
    const float xs[4] = {x0, x1, x0, x1}, ys[4] = {y0, y0, y1, y1}, us[4] = {u0, u1, u0, u1}, vs[4] = {v0, v0, v1, v1};
    for (int i = 0; i < 4; i++)
    {
        v[i].x = xs[i];
        v[i].y = ys[i];
        v[i].u = us[i];
        v[i].v = vs[i];
        v[i].c[0] = r;
        v[i].c[1] = g;
        v[i].c[2] = b;
        v[i].c[3] = a;
    }
    s_quads++;
}

GLuint NewGlTexture(int w, int h, const void *pixels)
{
    GLuint t = 0;
    gl.glGenTextures(1, &t);
    BindTexture(t);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    GLenum err = gl.glGetError();
    if (err != GL_NO_ERROR)
    {
        if (!s_oomLogged)
            LogFmt(LOG_ERROR, "GPU: texture %dx%d failed, GL error 0x%X (%llu MB of textures so far)", w, h, err,
                   (unsigned long long)(s_texBytes >> 20));
        s_oomLogged = true;
        gl.glDeleteTextures(1, &t);
        s_boundTex = 0;
        return 0;
    }
    s_texBytes += (uint64_t)w * h * 4;
    return t;
}

// Pixels as R, G, B, A bytes (SDL's ABGR8888), converted when the surface has another layout.
SDL_Surface *AsRgba(SDL_Surface *s)
{
    if (s->format->format == SDL_PIXELFORMAT_ABGR8888)
        return s;
    return SDL_ConvertSurfaceFormat(s, SDL_PIXELFORMAT_ABGR8888, 0);
}

void Upload(GLuint id, int x, int y, int w, int h, const void *pixels, int pitch)
{
    uint64_t t0 = NowUs();
    BindTexture(id);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    if (pitch == w * 4)
        gl.glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    else
    {
        // One call for the whole rectangle (Piglet tiles on the CPU on every call: a call per row was h of them): the rows are packed into a
        // contiguous buffer first (GL_UNPACK_ROW_LENGTH isn't known to work in Piglet).
        static std::vector<uint8_t> s_repack;
        s_repack.resize((size_t)w * h * 4);
        for (int row = 0; row < h; row++)
            memcpy(&s_repack[(size_t)row * w * 4], (const uint8_t *)pixels + (size_t)row * pitch, (size_t)w * 4);
        gl.glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, s_repack.data());
        if (s_repack.capacity() > ((size_t)16 << 20))
            std::vector<uint8_t>().swap(s_repack);
    }
    s_statUploads++;
    s_statUploadBytes += (uint64_t)w * h * 4;
    s_statUploadUs += NowUs() - t0;
}

// A place for w x h (plus a 1 px transparent border) on an atlas page; false if none is left.
bool AtlasAlloc(int w, int h, int &page, int &x, int &y)
{
    int bw = w + 2, bh = h + 2;
    for (size_t i = 0; i <= s_pages.size() && i < (size_t)kMaxPages; i++)
    {
        if (i == s_pages.size())
        {
            Page p;
            p.id = NewGlTexture(kPage, kPage, nullptr);
            if (!p.id)
                return false;
            s_pages.push_back(p);
            LogFmt(LOG_INFO, "GPU: atlas page %d (%dx%d)", (int)i, kPage, kPage);
        }
        Page &p = s_pages[i];
        if (p.x + bw > kPage)
        {
            p.shelfY += p.shelfH;
            p.x = 0;
            p.shelfH = 0;
        }
        if (p.shelfY + bh > kPage)
            continue;
        page = (int)i;
        x = p.x + 1;
        y = p.shelfY + 1;
        p.x += bw;
        if (bh > p.shelfH)
            p.shelfH = bh;
        p.live++;
        return true;
    }
    return false;
}

GpuTex *CreateFromRgba(SDL_Surface *rgba, Uint32 format)
{
    GpuTex *t = new GpuTex();
    t->w = rgba->w;
    t->h = rgba->h;
    t->format = format;
    int page = -1, x = 0, y = 0;
    if (t->w <= kAtlasMax && t->h <= kAtlasMax && AtlasAlloc(t->w, t->h, page, x, y))
    {
        // Bordered copy: the border stays transparent, so filtering at the edges never reads a
        // neighbour.
        std::vector<uint32_t> buf((size_t)(t->w + 2) * (t->h + 2), 0);
        for (int row = 0; row < t->h; row++)
            memcpy(&buf[(size_t)(row + 1) * (t->w + 2) + 1], (const uint8_t *)rgba->pixels + (size_t)row * rgba->pitch, t->w * 4);
        if (s_quads && s_batchTex == s_pages[page].id)
            Flush(); // not needed for correctness (new texels only), keeps uploads out of a pending draw
        Upload(s_pages[page].id, x - 1, y - 1, t->w + 2, t->h + 2, buf.data(), (t->w + 2) * 4);
        t->id = s_pages[page].id;
        t->page = page;
        t->ox = x;
        t->oy = y;
        t->texW = t->texH = kPage;
        return t;
    }
    t->id = NewGlTexture(t->w, t->h, nullptr);
    if (!t->id)
    {
        delete t;
        return nullptr;
    }
    Upload(t->id, 0, 0, t->w, t->h, rgba->pixels, rgba->pitch);
    t->texW = t->w;
    t->texH = t->h;
    s_live.insert(t);
    return t;
}

void Release(GpuTex *t)
{
    if (t->page >= 0)
    {
        Page &p = s_pages[t->page];
        if (--p.live == 0)
        {
            if (s_quads && s_batchTex == p.id)
                Flush(); // its texels get reused
            p.x = p.shelfY = p.shelfH = 0;
        }
    }
    else if (t->id)
    {
        if (s_quads && s_batchTex == t->id)
            Flush();
        if (s_boundTex == t->id)
            s_boundTex = 0;
        gl.glDeleteTextures(1, &t->id);
        s_texBytes -= (uint64_t)t->texW * t->texH * 4;
        s_live.erase(t);
    }
    t->magic = 0;
    delete t;
}

void Ortho(float *m)
{
    memset(m, 0, 16 * sizeof(float));
    m[0] = 2.0f / s_width;
    m[5] = -2.0f / s_height;
    m[10] = 1.0f;
    m[12] = -1.0f;
    m[13] = 1.0f;
    m[15] = 1.0f;
}

GLuint LoadShader(GLenum type, const unsigned char *blob, size_t size, unsigned format, const char *name)
{
#ifdef __ORBIS__
    // Retail Piglet has no compiler: the binary as captured. The blobs record the format Piglet
    // reported then; homebrew that ships its own passes 0. Try the recorded one, then 0.
    unsigned formats[2] = {format, 0};
    for (unsigned f : formats)
    {
        GLuint sh = gl.glCreateShader(type);
        if (!sh)
            return 0;
        gl.glShaderBinary(1, &sh, f, blob, (GLsizei)size);
        GLenum err = gl.glGetError();
        GLint ok = 0;
        gl.glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        char info[512] = "";
        gl.glGetShaderInfoLog(sh, sizeof(info) - 1, nullptr, info);
        LogFmt(err == GL_NO_ERROR && ok ? LOG_INFO : LOG_WARN, "GPU: shader %s %s (%u bytes, format 0x%X): GL error 0x%X, status %d %s",
               name, type == GL_VERTEX_SHADER ? "vertex" : "fragment", (unsigned)size, f, err, ok, info);
        if (err == GL_NO_ERROR && ok)
            return sh;
        gl.glDeleteShader(sh);
        if (f == 0)
            break;
    }
    return 0;
#else
    // Host: the same shader from the GLSL source the container carries (after a 16-byte header).
    (void)format;
    uint32_t len = 0;
    memcpy(&len, blob + 12, 4);
    std::string src((const char *)blob + 16, len < size - 16 ? len : 0);
    const char *p = src.c_str();
    GLuint sh = gl.glCreateShader(type);
    gl.glShaderSource(sh, 1, &p, nullptr);
    gl.glCompileShader(sh);
    GLint ok = 0;
    gl.glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
        char info[1024] = "";
        gl.glGetShaderInfoLog(sh, sizeof(info) - 1, nullptr, info);
        LogFmt(LOG_ERROR, "GPU: shader %s from source failed: %s", name, info);
        gl.glDeleteShader(sh);
        return 0;
    }
    return sh;
#endif
}

bool LinkProgram(Program &p, const char *name, const unsigned char *vs, size_t vsSize, unsigned vsFormat, const unsigned char *fs,
                 size_t fsSize, unsigned fsFormat, std::string *error)
{
    uint64_t t0 = NowUs();
    GLuint v = LoadShader(GL_VERTEX_SHADER, vs, vsSize, vsFormat, name);
    GLuint f = v ? LoadShader(GL_FRAGMENT_SHADER, fs, fsSize, fsFormat, name) : 0;
    if (!v || !f)
    {
        if (v)
            gl.glDeleteShader(v);
        *error = std::string("shader binaries of \"") + name + "\" rejected";
        return false;
    }
    p.id = gl.glCreateProgram();
    gl.glAttachShader(p.id, v);
    gl.glAttachShader(p.id, f);
    gl.glLinkProgram(p.id);
    gl.glDeleteShader(v);
    gl.glDeleteShader(f);
    GLint ok = 0, attribs = 0, uniforms = 0;
    gl.glGetProgramiv(p.id, GL_LINK_STATUS, &ok);
    char info[512] = "";
    gl.glGetProgramInfoLog(p.id, sizeof(info) - 1, nullptr, info);
    gl.glGetProgramiv(p.id, GL_ACTIVE_ATTRIBUTES, &attribs);
    gl.glGetProgramiv(p.id, GL_ACTIVE_UNIFORMS, &uniforms);
    LogFmt(ok ? LOG_INFO : LOG_ERROR, "GPU: program %s link %d (%d attributes, %d uniforms), %.1f ms %s", name, ok, attribs, uniforms,
           (NowUs() - t0) / 1000.0, info);
    if (!ok)
    {
        gl.glDeleteProgram(p.id);
        p.id = 0;
        *error = std::string("program \"") + name + "\" doesn't link";
        return false;
    }
    return true;
}
} // namespace

// ---- GPU set-up and frames ----

bool RenderGlInit(int width, int height, std::string *error)
{
    s_width = width;
    s_height = height;
    if (!LinkProgram(s_generic, "generic", kGenericVs, sizeof(kGenericVs), kGenericVsFormat, kGenericFs, sizeof(kGenericFs),
                     kGenericFsFormat, error))
        return false;
    Program &g = s_generic;
    g.pos = gl.glGetAttribLocation(g.id, "attr_Position");
    g.uv = gl.glGetAttribLocation(g.id, "attr_TexCoord0");
    g.color = gl.glGetAttribLocation(g.id, "attr_Color");
    g.mvp = gl.glGetUniformLocation(g.id, "u_ModelViewProjectionMatrix");
    g.base = gl.glGetUniformLocation(g.id, "u_BaseColor");
    g.vert = gl.glGetUniformLocation(g.id, "u_VertColor");
    g.tex = gl.glGetUniformLocation(g.id, "u_DiffuseMap");
    g.at = gl.glGetUniformLocation(g.id, "u_AlphaTest");
    LogFmt(LOG_INFO, "GPU: generic attributes pos %d uv %d color %d; uniforms mvp %d base %d vert %d tex %d alphatest %d", g.pos, g.uv,
           g.color, g.mvp, g.base, g.vert, g.tex, g.at);
    if (g.pos < 0 || g.uv < 0 || g.color < 0 || g.mvp < 0 || g.tex < 0)
    {
        *error = "generic program: attribute/uniform missing";
        return false;
    }
    if (!LinkProgram(s_blit, "blit", kBlitVs, sizeof(kBlitVs), kBlitVsFormat, kBlitFs, sizeof(kBlitFs), kBlitFsFormat, error))
        return false;
    s_blit.pos = gl.glGetAttribLocation(s_blit.id, "a_pos");
    s_blit.uv = gl.glGetAttribLocation(s_blit.id, "a_uv");
    s_blit.tex = gl.glGetUniformLocation(s_blit.id, "u_tex");
    if (s_blit.pos < 0 || s_blit.uv < 0 || s_blit.tex < 0)
    {
        *error = "blit program: attribute/uniform missing";
        return false;
    }

    // Uniforms never change: pixel coordinates, colour = vertex colour, no alpha test, unit 0.
    float m[16];
    Ortho(m);
    UseProgram(g);
    gl.glUniformMatrix4fv(g.mvp, 1, GL_FALSE, m);
    if (g.base >= 0)
        gl.glUniform4f(g.base, 0, 0, 0, 0);
    if (g.vert >= 0)
        gl.glUniform4f(g.vert, 1, 1, 1, 1);
    if (g.at >= 0)
        gl.glUniform1i(g.at, 0);
    gl.glUniform1i(g.tex, 0);
    UseProgram(s_blit);
    gl.glUniform1i(s_blit.tex, 0);
    gl.glActiveTexture(GL_TEXTURE0);
    gl.glBindBuffer(GL_ARRAY_BUFFER, 0); // client-side arrays
    gl.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    for (int q = 0; q < kMaxQuads; q++)
    {
        GLushort *i = s_indices + q * 6;
        GLushort v = (GLushort)(q * 4);
        i[0] = v;
        i[1] = v + 1;
        i[2] = v + 2;
        i[3] = v + 2;
        i[4] = v + 1;
        i[5] = v + 3;
    }
    gl.glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    gl.glViewport(0, 0, width, height);

    uint32_t white[16];
    for (int i = 0; i < 16; i++)
        white[i] = 0xFFFFFFFFu;
    SDL_Surface *ws = SDL_CreateRGBSurfaceWithFormatFrom(white, 4, 4, 32, 16, SDL_PIXELFORMAT_ABGR8888);
    s_white = ws ? CreateFromRgba(ws, SDL_PIXELFORMAT_ABGR8888) : nullptr;
    if (ws)
        SDL_FreeSurface(ws);
    if (!s_white || s_white->page < 0)
    {
        *error = "atlas page for the white texel failed";
        return false;
    }
    GLenum err = gl.glGetError();
    if (err != GL_NO_ERROR)
    {
        char b[64];
        snprintf(b, sizeof(b), "GL set-up error 0x%X", err);
        *error = b;
        return false;
    }
    RenderGlBeginFrame();
    s_statSince = NowUs();
    return true;
}

void RenderGlBeginFrame()
{
    // Alpha stays 1 everywhere (in case the system composites by it): cleared once per frame, then
    // masked off for every draw.
    gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.glClearColor(0, 0, 0, 1);
    gl.glClear(GL_COLOR_BUFFER_BIT);
    gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
}

void RenderGlEndFrame()
{
    Flush();
    s_statFrames++;
}

bool RenderGlTestFrame(std::string *error)
{
    uint32_t checker[64 * 64];
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++)
            checker[y * 64 + x] = ((x / 8 + y / 8) & 1) ? 0xFFFFFFFFu : 0xFF808080u;
    uint64_t t0 = NowUs();
    SDL_Surface *cs = SDL_CreateRGBSurfaceWithFormatFrom(checker, 64, 64, 32, 256, SDL_PIXELFORMAT_ABGR8888);
    GLuint tex = cs ? NewGlTexture(64, 64, cs->pixels) : 0;
    if (cs)
        SDL_FreeSurface(cs);
    if (!tex)
    {
        *error = "test texture upload failed";
        return false;
    }
    uint64_t t1 = NowUs();
    RenderGlBeginFrame();
    gl.glClearColor(8 / 255.0f, 20 / 255.0f, 50 / 255.0f, 1.0f);
    gl.glClear(GL_COLOR_BUFFER_BIT);
    AddQuad(tex, false, 100, 100, 300, 300, 0, 0, 1, 1, 255, 0, 0, 255); // red-tinted checker, top-left
    Flush();
    GLenum err = gl.glGetError();
    gl.glFinish();
    uint64_t t2 = NowUs();
    // GL reads bottom-up: the quad should come back at y = height - 150, not at y = 150.
    uint8_t quad[4] = {0}, mirrored[4] = {0}, centre[4] = {0};
    gl.glReadPixels(150, s_height - 150, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, quad);
    gl.glReadPixels(150, 150, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, mirrored);
    gl.glReadPixels(s_width / 2, s_height / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, centre);
    GLenum readErr = gl.glGetError();
    LogFmt(LOG_INFO, "GPU: test frame: draw GL error 0x%X, read-back GL error 0x%X: quad area %u,%u,%u,%u; mirrored area %u,%u,%u,%u; "
                     "centre %u,%u,%u,%u (expect red-ish, dark blue, dark blue); texture %.2f ms, clear+quad+finish %.2f ms",
           err, readErr, quad[0], quad[1], quad[2], quad[3], mirrored[0], mirrored[1], mirrored[2], mirrored[3], centre[0], centre[1],
           centre[2], centre[3], (t1 - t0) / 1000.0, (t2 - t1) / 1000.0);
    BindTexture(0);
    gl.glDeleteTextures(1, &tex);
    s_texBytes -= 64 * 64 * 4;
    // The test must never reach the screen (gpu.cpp no longer swaps it; the splash draws over this): the splash colour.
    gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.glClearColor(8 / 255.0f, 20 / 255.0f, 50 / 255.0f, 1.0f);
    gl.glClear(GL_COLOR_BUFFER_BIT);
    gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    if (err != GL_NO_ERROR)
    {
        char b[64];
        snprintf(b, sizeof(b), "test quad: GL error 0x%X", err);
        *error = b;
        return false;
    }
    return true;
}

bool RenderGlBlitSurface(SDL_Surface *s)
{
    if (!s_frameTex)
    {
        s_frameTex = NewGlTexture(s_width, s_height, nullptr);
        if (!s_frameTex)
            return false;
    }
    // XBGR8888 is R, G, B, X in memory: GL_RGBA (the X byte is never blended: blending is off).
    Upload(s_frameTex, 0, 0, s->w, s->h, s->pixels, s->pitch);
    static const float pos[] = {-1, 1, 1, 1, -1, -1, 1, -1};
    static const float uv[] = {0, 0, 1, 0, 0, 1, 1, 1};
    UseProgram(s_blit);
    BindTexture(s_frameTex);
    if (s_blendOn != 0)
    {
        gl.glDisable(GL_BLEND);
        s_blendOn = 0;
    }
    gl.glEnableVertexAttribArray(s_blit.pos);
    gl.glEnableVertexAttribArray(s_blit.uv);
    gl.glVertexAttribPointer(s_blit.pos, 2, GL_FLOAT, GL_FALSE, 0, pos);
    gl.glVertexAttribPointer(s_blit.uv, 2, GL_FLOAT, GL_FALSE, 0, uv);
    gl.glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    gl.glDisableVertexAttribArray(s_blit.pos);
    gl.glDisableVertexAttribArray(s_blit.uv);
    s_statDraws++;
    s_statFrames++;
    return true;
}

void RenderTextureReport(const char *why)
{
    if (!s_gpuR)
        return;
    uint64_t atlas = (uint64_t)s_pages.size() * kPage * kPage * 4, own = 0;
    std::vector<GpuTex *> big(s_live.begin(), s_live.end());
    for (GpuTex *t : big)
        own += (uint64_t)t->texW * t->texH * 4;
    std::sort(big.begin(), big.end(), [](GpuTex *a, GpuTex *b) { return (int64_t)a->texW * a->texH > (int64_t)b->texW * b->texH; });
    std::string top;
    for (size_t i = 0; i < big.size() && i < 8; i++)
        top += (i ? ", " : "") + std::to_string(big[i]->texW) + "x" + std::to_string(big[i]->texH);
    LogFmt(LOG_INFO, "GPU textures (%s): %llu MB counted = %llu MB atlas pages (%d) + %llu MB in %zu own textures; largest: %s", why,
           (unsigned long long)(s_texBytes >> 20), (unsigned long long)(atlas >> 20), (int)s_pages.size(), (unsigned long long)(own >> 20),
           big.size(), top.c_str());
}

void RenderSetProcResolver(void *(*fn)(const char *))
{
    s_procResolver = fn;
}


void RenderUseGpu(SDL_Renderer *r)
{
    s_gpuR = r;
    LogFmt(LOG_INFO, "GPU: the UI draws through GLES2 from now on");
}

bool RenderGpuActive()
{
    return s_gpuR != nullptr;
}

void RenderGlLogStats(double swapMs)
{
    s_statSwapUs += (uint64_t)(swapMs * 1000.0);
    uint64_t now = NowUs();
    if (now - s_statSince < 10000000ull || !s_statFrames)
        return;
    double f = (double)s_statFrames;
    LogFmt(LOG_INFO, "GPU frames: %llu in %.1f s; per frame %.1f draws, %.0f quads, flush %.2f ms, swap %.2f ms; uploads %.1f (%.0f KB, "
                     "%.2f ms); textures %llu MB, %d atlas pages",
           (unsigned long long)s_statFrames, (now - s_statSince) / 1e6, s_statDraws / f, s_statQuads / f, s_statFlushUs / 1000.0 / f,
           s_statSwapUs / 1000.0 / f, s_statUploads / f, s_statUploadBytes / 1024.0 / f, s_statUploadUs / 1000.0 / f,
           (unsigned long long)(s_texBytes >> 20), (int)s_pages.size());
    s_statFrames = s_statDraws = s_statQuads = s_statUploads = s_statUploadBytes = s_statUploadUs = s_statFlushUs = s_statSwapUs = 0;
    s_statSince = now;
}

// ---- The SDL-shaped calls ----

SDL_Texture *RCreateTextureFromSurface(SDL_Renderer *r, SDL_Surface *s)
{
    if (!s_gpuR || r != s_gpuR)
        return SDL_CreateTextureFromSurface(r, s);
    if (!s)
        return nullptr;
    SDL_Surface *rgba = AsRgba(s);
    if (!rgba)
        return nullptr;
    GpuTex *t = CreateFromRgba(rgba, SDL_PIXELFORMAT_ABGR8888);
    if (rgba != s)
        SDL_FreeSurface(rgba);
    if (t)
        t->blend = SDL_ISPIXELFORMAT_ALPHA(s->format->format) ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE; // as SDL does
    return (SDL_Texture *)t;
}

SDL_Texture *RCreateTexture(SDL_Renderer *r, Uint32 format, int access, int w, int h)
{
    if (!s_gpuR || r != s_gpuR)
        return SDL_CreateTexture(r, format, access, w, h);
    if (access == SDL_TEXTUREACCESS_TARGET)
    {
        SDL_SetError("render targets are not used on the GPU renderer");
        return nullptr;
    }
    GpuTex *t = new GpuTex();
    t->w = t->texW = w;
    t->h = t->texH = h;
    t->format = format;
    t->id = NewGlTexture(w, h, nullptr);
    if (!t->id)
    {
        delete t;
        SDL_SetError("GL texture failed");
        return nullptr;
    }
    s_live.insert(t);
    return (SDL_Texture *)t;
}

int RUpdateTexture(SDL_Texture *tex, const SDL_Rect *rect, const void *pixels, int pitch)
{
    if (!IsGpu(tex))
        return SDL_UpdateTexture(tex, rect, pixels, pitch);
    GpuTex *t = (GpuTex *)tex;
    SDL_Rect full = {0, 0, t->w, t->h};
    const SDL_Rect &rc = rect ? *rect : full;
    SDL_Surface *view = SDL_CreateRGBSurfaceWithFormatFrom((void *)pixels, rc.w, rc.h, 32, pitch, t->format);
    if (!view)
        return -1;
    SDL_Surface *rgba = AsRgba(view);
    if (rgba)
    {
        if (s_quads && s_batchTex == t->id)
            Flush();
        Upload(t->id, t->ox + rc.x, t->oy + rc.y, rc.w, rc.h, rgba->pixels, rgba->pitch);
    }
    if (rgba && rgba != view)
        SDL_FreeSurface(rgba);
    SDL_FreeSurface(view);
    return rgba ? 0 : -1;
}

void RDestroyTexture(SDL_Texture *t)
{
    if (IsGpu(t))
        Release((GpuTex *)t);
    else
        SDL_DestroyTexture(t);
}

int RSetTextureBlendMode(SDL_Texture *t, SDL_BlendMode mode)
{
    if (!IsGpu(t))
        return SDL_SetTextureBlendMode(t, mode);
    ((GpuTex *)t)->blend = mode;
    return 0;
}

int RSetTextureColorMod(SDL_Texture *t, Uint8 r, Uint8 g, Uint8 b)
{
    if (!IsGpu(t))
        return SDL_SetTextureColorMod(t, r, g, b);
    GpuTex *x = (GpuTex *)t;
    x->r = r;
    x->g = g;
    x->b = b;
    return 0;
}

int RSetTextureAlphaMod(SDL_Texture *t, Uint8 a)
{
    if (!IsGpu(t))
        return SDL_SetTextureAlphaMod(t, a);
    ((GpuTex *)t)->a = a;
    return 0;
}

int RQueryTexture(SDL_Texture *t, Uint32 *format, int *access, int *w, int *h)
{
    if (!IsGpu(t))
        return SDL_QueryTexture(t, format, access, w, h);
    GpuTex *x = (GpuTex *)t;
    if (format)
        *format = x->format;
    if (access)
        *access = SDL_TEXTUREACCESS_STATIC;
    if (w)
        *w = x->w;
    if (h)
        *h = x->h;
    return 0;
}

int RRenderCopy(SDL_Renderer *r, SDL_Texture *tex, const SDL_Rect *src, const SDL_Rect *dst)
{
    if (!s_gpuR || r != s_gpuR)
        return SDL_RenderCopy(r, tex, src, dst);
    if (!IsGpu(tex))
        return -1;
    GpuTex *t = (GpuTex *)tex;
    SDL_Rect s = src ? *src : SDL_Rect{0, 0, t->w, t->h};
    SDL_Rect d = dst ? *dst : SDL_Rect{0, 0, s_width, s_height};
    if (s.w <= 0 || s.h <= 0 || d.w <= 0 || d.h <= 0)
        return 0;
    float iw = 1.0f / t->texW, ih = 1.0f / t->texH;
    bool blend = t->blend != SDL_BLENDMODE_NONE;
    AddQuad(t->id, blend, (float)d.x, (float)d.y, (float)(d.x + d.w), (float)(d.y + d.h), (t->ox + s.x) * iw, (t->oy + s.y) * ih,
            (t->ox + s.x + s.w) * iw, (t->oy + s.y + s.h) * ih, t->r, t->g, t->b, blend ? t->a : 255);
    return 0;
}

int RSetRenderTarget(SDL_Renderer *r, SDL_Texture *t)
{
    if (!s_gpuR || r != s_gpuR)
        return SDL_SetRenderTarget(r, t);
    return t ? -1 : 0;
}

int RSetRenderDrawBlendMode(SDL_Renderer *r, SDL_BlendMode mode)
{
    if (!s_gpuR || r != s_gpuR)
        return SDL_SetRenderDrawBlendMode(r, mode);
    s_drawBlend = mode;
    return 0;
}

int RSetRenderDrawColor(SDL_Renderer *r, Uint8 cr, Uint8 cg, Uint8 cb, Uint8 ca)
{
    if (!s_gpuR || r != s_gpuR)
        return SDL_SetRenderDrawColor(r, cr, cg, cb, ca);
    s_drawR = cr;
    s_drawG = cg;
    s_drawB = cb;
    s_drawA = ca;
    return 0;
}

int RRenderFillRect(SDL_Renderer *r, const SDL_Rect *rect)
{
    if (!s_gpuR || r != s_gpuR)
        return SDL_RenderFillRect(r, rect);
    SDL_Rect d = rect ? *rect : SDL_Rect{0, 0, s_width, s_height};
    if (d.w <= 0 || d.h <= 0)
        return 0;
    // The centre of the 4x4 white block: every sample is white whatever the filtering.
    float u = (s_white->ox + 2) / (float)kPage, v = (s_white->oy + 2) / (float)kPage;
    bool blend = s_drawBlend != SDL_BLENDMODE_NONE;
    AddQuad(s_white->id, blend, (float)d.x, (float)d.y, (float)(d.x + d.w), (float)(d.y + d.h), u, v, u, v, s_drawR, s_drawG, s_drawB,
            blend ? s_drawA : 255);
    return 0;
}

int RRenderClear(SDL_Renderer *r)
{
    if (!s_gpuR || r != s_gpuR)
        return SDL_RenderClear(r);
    s_quads = 0; // everything batched is covered
    gl.glClearColor(s_drawR / 255.0f, s_drawG / 255.0f, s_drawB / 255.0f, 1.0f);
    gl.glClear(GL_COLOR_BUFFER_BIT);
    return 0;
}

// ---- trailer frames (NV12) ----
namespace
{
struct Fence;
struct VideoGl
{
    GLuint y = 0, uv = 0;      // luminance textures: Y (pitch x alignedH), interleaved U/V (pitch x alignedH / 2): the ring's current pair
    // Uploaded frames go round a ring of 2 Y/UV pairs (1 if the second didn't fit): the CPU tiles an upload straight into the texture's memory,
    // so the pair a still-queued draw samples is never the one written. ringFence[i] is set when the ring moved on from pair i (everything that
    // reads it is issued by then) and checked before pair i is written again.
    GLuint ringY[2] = {0, 0}, ringUv[2] = {0, 0};
    Fence *ringFence[2] = {nullptr, nullptr};
    int ring = 0, ringSize = 0;  // current pair; pairs allocated (0 in zero-copy mode: y / uv are render targets then)
    GLuint yFbo = 0, uvFbo = 0; // zero-copy: y / uv are RGBA render targets (a luminance texture can't be drawn into), filled by a quad per plane
    // Zero-copy: the targets come from a ring of zcN (up to 3, avplayer_zc_ring) pairs, one per decoder frame; y / uv / yFbo / uvFbo are the current one.
    GLuint zy[3] = {0, 0, 0}, zuv[3] = {0, 0, 0}, zyFbo[3] = {0, 0, 0}, zuvFbo[3] = {0, 0, 0};
    int zcN = 0, zcCur = 0;
    GLuint yw = 0, uvw = 0;    // zero-copy: the same planes as textures backed by the decoder's memory (read once, by the quad into y / uv)
    int texW = 0, texH = 0;
    GLuint c = 0, cFbo = 0;    // stage 1: C' at chroma size
    GLuint p = 0, pFbo = 0;    // stage 2: positive and negative halves at full size
    GLuint n = 0, nFbo = 0;
    int w = 0, h = 0, cw = 0, ch = 0;
    bool have = false;         // a frame is in the targets
    bool zeroCopy = false;     // y / uv are GL textures backed by the decoder's memory (glTexImageResourceSCE), not uploaded copies
    YuvPlan plan;
    int planKey = -1;
} s_vgl;
bool s_videoCpu = false;          // CPU conversion (CPU renderer, or the GPU path failed)

// ---- fences: never glFinish on a per-frame path ----
// Three kinds, picked once (avplayer_zc_fence = auto | gl | egl | time in download_options.txt, auto in that order):
//  - GL: glFenceSync / glClientWaitSync. Piglet has the entry points, but on the console's libScePigletv2VSH.sprx the creation of a GL sync object
//    is a stub that returns 0 (decompiled: pglSyncCreate's type 2 calls `xor eax, eax; ret`), so glFenceSync always returns NULL there. Host (Mesa) ok.
//    glClientWaitSync flags: the flush bit is always set (what a conforming GL needs for a fence to signal).
//  - EGL: the module's own scene sync, eglPigletCreateSyncSCE(dpy, 0x30FA, NULL) / eglPigletClientWaitSyncSCE(dpy, sync, flags, timeout) /
//    eglPigletDestroySyncSCE (gpu.cpp resolves them, RenderSetEglSync). Signalled when the scene open at creation is done (code read, not proven);
//    flag bit 0 flushes the context (not used for the per-frame polls: the swap submits). Returns 0x30F5 timeout expired / 0x30F6 satisfied / 0 failed.
//  - TIME: no GPU signal at all: "done" kUs after creation (avplayer_zc_hold_ms, default 12: the plane copies of a frame are ~3 MB read once), so
//    the decoder runs at its own speed when the GPU keeps up. A diagnostic and a last resort, logged.
enum FenceKind
{
    FK_UNDECIDED = -1,
    FK_NONE = 0,
    FK_GL,
    FK_EGL,
    FK_TIME,
};
struct Fence
{
    int kind;
    void *obj;
    uint64_t created;
};
typedef void *(*PfnEglCreateSync)(void *dpy, unsigned type, const int *attribs);
typedef int (*PfnEglClientWaitSync)(void *dpy, void *sync, int flags, uint64_t timeout);
typedef unsigned (*PfnEglDestroySync)(void *dpy, void *sync);
const unsigned kSyncGpuCommandsComplete = 0x9117, kSyncFlushBit = 1, kSyncTimeoutExpired = 0x911B, kSyncWaitFailed = 0x911D;
const unsigned kEglSyncScene = 0x30FA, kEglTimeoutExpired = 0x30F5;
uint64_t s_fenceHoldUs = 12000;
int s_glFenceOk = -1, s_eglFenceOk = -1; // -1 not tried
bool s_eglDemoted = false;               // the zero-copy self-test found the EGL fence unreliable
bool s_fenceLogged[4] = {false, false, false, false};
void *s_eglDpy = nullptr;
PfnEglCreateSync s_eglCreateSync = nullptr;
PfnEglClientWaitSync s_eglClientWait = nullptr;
PfnEglDestroySync s_eglDestroySync = nullptr;

const char *FenceKindName(int k)
{
    return k == FK_GL ? "GL fence" : k == FK_EGL ? "EGL scene sync" : k == FK_TIME ? "timed hold" : "none";
}

bool GlFenceWorks()
{
    if (s_glFenceOk >= 0)
        return s_glFenceOk == 1;
    if ((!gl.glFenceSync || !gl.glClientWaitSync || !gl.glDeleteSync) && s_procResolver)
    {
        // Not exported by name: maybe registered behind eglGetProcAddress (like the GL_SCE_* functions).
        if (!gl.glFenceSync)
            gl.glFenceSync = (PfnFenceSync)s_procResolver("glFenceSync");
        if (!gl.glClientWaitSync)
            gl.glClientWaitSync = (PfnClientWaitSync)s_procResolver("glClientWaitSync");
        if (!gl.glDeleteSync)
            gl.glDeleteSync = (PfnDeleteSync)s_procResolver("glDeleteSync");
    }
    s_glFenceOk = 0;
    if (!gl.glFenceSync || !gl.glClientWaitSync || !gl.glDeleteSync)
    {
        LogFmt(LOG_WARN, "GPU: GL fences: entry points missing");
        return false;
    }
    gl.glGetError();
    void *f = gl.glFenceSync(kSyncGpuCommandsComplete, 0);
    GLenum err = gl.glGetError();
    if (f)
    {
        gl.glDeleteSync(f);
        s_glFenceOk = 1;
    }
    LogFmt(f ? LOG_INFO : LOG_WARN, "GPU: glFenceSync test: %s (GL error 0x%X)", f ? "a sync object" : "NULL: no GL fences in this Piglet", (unsigned)err);
    return f != nullptr;
}

bool EglFenceWorks()
{
    if (s_eglFenceOk >= 0)
        return s_eglFenceOk == 1 && !s_eglDemoted;
    s_eglFenceOk = 0;
    if (!s_eglDpy || !s_eglCreateSync || !s_eglClientWait || !s_eglDestroySync)
    {
        LogFmt(LOG_WARN, "GPU: EGL scene sync: entry points missing (display %p, create %p, wait %p, destroy %p)", s_eglDpy, (void *)s_eglCreateSync,
               (void *)s_eglClientWait, (void *)s_eglDestroySync);
        return false;
    }
    void *f = s_eglCreateSync(s_eglDpy, kEglSyncScene, nullptr);
    LogFmt(f ? LOG_INFO : LOG_WARN, "GPU: eglPigletCreateSyncSCE(scene) test: %p", f);
    if (f)
    {
        s_eglDestroySync(s_eglDpy, f);
        s_eglFenceOk = 1;
    }
    return f != nullptr;
}

// The kind of the next fence. The upload ring (the default trailer path) only ever uses a GL fence or the timed hold; the EGL scene sync is for
// zero-copy (avplayer_zc_fence = auto | gl | egl | time; auto = GL, EGL, then time).
int FenceKindPick(bool zeroCopy)
{
    static bool optionRead = false;
    static std::string want;
    if (!optionRead)
    {
        optionRead = true;
        want = DownloadOptionString("avplayer_zc_fence");
        std::string hold = DownloadOptionString("avplayer_zc_hold_ms");
        if (!hold.empty() && atoi(hold.c_str()) > 0 && atoi(hold.c_str()) <= 100)
            s_fenceHoldUs = (uint64_t)atoi(hold.c_str()) * 1000;
    }
    int kind = FK_TIME;
    if (zeroCopy && want == "time")
        kind = FK_TIME;
    else if ((!zeroCopy || want.empty() || want == "auto" || want == "gl") && GlFenceWorks())
        kind = FK_GL;
    else if (zeroCopy && (want.empty() || want == "auto" || want == "egl") && EglFenceWorks())
        kind = FK_EGL;
    int slot = (zeroCopy ? 2 : 0) + (kind == FK_TIME ? 1 : 0);
    if (!s_fenceLogged[slot])
    {
        s_fenceLogged[slot] = true;
        LogFmt(kind == FK_TIME ? LOG_WARN : LOG_INFO, "GPU: fences for the %s: %s%s", zeroCopy ? "decoder's zero-copy frames" : "upload ring", FenceKindName(kind),
               kind == FK_TIME ? " (done avplayer_zc_hold_ms after creation: no GPU signal)" : "");
    }
    return kind;
}

// A fence behind everything issued so far.
Fence *FenceNew(bool zeroCopy)
{
    int kind = FenceKindPick(zeroCopy);
    void *obj = nullptr;
    if (kind == FK_GL)
    {
        obj = gl.glFenceSync(kSyncGpuCommandsComplete, 0);
        if (!obj)
            return nullptr;
    }
    else if (kind == FK_EGL)
    {
        obj = s_eglCreateSync(s_eglDpy, kEglSyncScene, nullptr);
        if (!obj)
            return nullptr;
    }
    Fence *f = new Fence;
    f->kind = kind;
    f->obj = obj;
    f->created = NowUs();
    return f;
}

void FenceDrop(Fence *&f)
{
    if (!f)
        return;
    if (f->kind == FK_GL && f->obj)
        gl.glDeleteSync(f->obj);
    else if (f->kind == FK_EGL && f->obj)
        s_eglDestroySync(s_eglDpy, f->obj);
    delete f;
    f = nullptr;
}

// The fence signalled? Waits up to timeoutNs (0 only looks); flush = submit the context's pending commands first (EGL kind; the GL kind always does).
// When it has, or failed, it is deleted and cleared. 1 done, 0 pending, -1 failed.
int FenceCheck(Fence *&f, uint64_t timeoutNs, bool flush = false)
{
    if (!f)
        return 1;
    int result = 0;
    if (f->kind == FK_GL)
    {
        unsigned r = gl.glClientWaitSync(f->obj, kSyncFlushBit, timeoutNs);
        result = r == kSyncTimeoutExpired ? 0 : r == kSyncWaitFailed ? -1 : 1;
    }
    else
    {
        uint64_t deadline = NowUs() + timeoutNs / 1000;
        bool first = true;
        while (true)
        {
            if (f->kind == FK_EGL)
            {
                // The timeout argument stays 0 (its unit isn't known): the wait here is our own loop.
                int r = s_eglClientWait(s_eglDpy, f->obj, flush && first ? 1 : 0, 0);
                result = (unsigned)r == kEglTimeoutExpired ? 0 : r == 0 ? -1 : 1;
            }
            else
                result = NowUs() - f->created >= s_fenceHoldUs ? 1 : 0;
            first = false;
            if (result != 0 || NowUs() >= deadline)
                break;
            usleep(200);
        }
    }
    if (result == 0)
        return 0;
    FenceDrop(f);
    return result;
}
std::string s_videoWhy;
std::vector<uint8_t> s_zcStage; // zero-copy frames copied out for the CPU converter (slow: write-combined memory)
// A marker file exists while the GPU conversion has not yet run 20 frames of this player: if the app dies in it, the next
// player finds the marker and converts on the CPU (delete the file to try the GPU again).
const char *const kVideoMarker = "/user/data/FPKGi/video_gl_start.txt";
bool s_videoGuardChecked = false, s_videoGuardPending = false;
int s_videoGpuFrames = 0, s_videoFrames = 0, s_videoDraws = 0;

void VideoGuardClear()
{
#ifndef HOST_SMOKE
    if (s_videoGuardPending)
        unlink(kVideoMarker);
#endif
    s_videoGuardPending = false;
}
SDL_Texture *s_videoTex = nullptr; // CPU conversion result
int s_videoTexW = 0, s_videoTexH = 0;
std::vector<uint8_t> s_videoRgba;

GLuint LumTexture(int w, int h, bool nearest)
{
    GLuint t = 0;
    gl.glGenTextures(1, &t);
    BindTexture(t);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, nearest ? GL_NEAREST : GL_LINEAR);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, nearest ? GL_NEAREST : GL_LINEAR);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, w, h, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, nullptr);
    s_texBytes += (uint64_t)w * h;
    return t;
}

bool Target(GLuint &tex, GLuint &fbo, int w, int h)
{
    uint64_t before = s_texBytes;
    tex = NewGlTexture(w, h, nullptr);
    if (!tex)
    {
        LogFmt(LOG_WARN, "Video: render target %dx%d: no texture memory (%llu MB of textures, GL error 0x%X)", w, h,
               (unsigned long long)(before >> 20), (unsigned)gl.glGetError());
        return false;
    }
    gl.glGenFramebuffers(1, &fbo);
    gl.glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    GLenum status = gl.glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE)
        LogFmt(LOG_WARN, "Video: render target %dx%d: glCheckFramebufferStatus 0x%X", w, h, (unsigned)status);
    return status == GL_FRAMEBUFFER_COMPLETE;
}

// avplayer_zerocopy=2: GnmDriver converts the decoder's frames (end of this file).
bool s_gnmVideo = false;
bool GnmVideoFrame(const uint8_t *y, const uint8_t *uv, int pitch, int w, int h, bool bt709, bool fullRange);
bool GnmPromote(uint64_t waitUs);
void GnmVideoFree();
GLuint GnmShownTexture();
uint64_t GnmDrawWaitUs();
bool GnmEarly();

void FreeVideoGl()
{
    GnmVideoFree();
    for (int i = 0; i < 2; i++)
        FenceDrop(s_vgl.ringFence[i]);
    // y / uv (and the Fbos of the zero-copy targets) are copies of the rings' ids: the rings own the textures.
    GLuint texs[16] = {s_vgl.c,       s_vgl.p,       s_vgl.n,       s_vgl.yw,      s_vgl.uvw,     s_vgl.ringY[0], s_vgl.ringY[1], s_vgl.ringUv[0],
                       s_vgl.ringUv[1], s_vgl.zy[0], s_vgl.zy[1],   s_vgl.zy[2],   s_vgl.zuv[0],  s_vgl.zuv[1],   s_vgl.zuv[2],   0};
    for (GLuint t : texs)
        if (t)
            gl.glDeleteTextures(1, &t);
    GLuint fbos[9] = {s_vgl.cFbo,     s_vgl.pFbo,     s_vgl.nFbo,     s_vgl.zyFbo[0],  s_vgl.zyFbo[1],
                      s_vgl.zyFbo[2], s_vgl.zuvFbo[0], s_vgl.zuvFbo[1], s_vgl.zuvFbo[2]};
    for (GLuint f : fbos)
        if (f && gl.glDeleteFramebuffers)
            gl.glDeleteFramebuffers(1, &f);
    s_boundTex = 0;
    s_vgl = VideoGl();
}

// The white block of atlas page 0 (constants are white x vertex colour).
void WhiteUv(float &u, float &v)
{
    u = (s_white->ox + s_white->w / 2.0f) / s_white->texW;
    v = (s_white->oy + s_white->h / 2.0f) / s_white->texH;
}

enum BlendOp
{
    OP_REPLACE,
    OP_ADD,
    OP_SUB, // dst - src
};

// One full-target (or dst rect) quad of tex x colour, blended by op; drawn at once.
void VideoQuad(GLuint tex, BlendOp op, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, Uint8 r, Uint8 g,
               Uint8 b)
{
    Flush();
    if (op != OP_REPLACE)
    {
        gl.glBlendFunc(GL_ONE, GL_ONE);
        gl.glBlendEquation(op == OP_SUB ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD);
    }
    AddQuad(tex, op != OP_REPLACE, x0, y0, x1, y1, u0, v0, u1, v1, r, g, b, 255);
    Flush();
    if (op != OP_REPLACE)
    {
        gl.glBlendEquation(GL_FUNC_ADD);
        gl.glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }
}

void FullQuad(GLuint tex, BlendOp op, float u0, float v0, float u1, float v1, Uint8 r, Uint8 g, Uint8 b)
{
    VideoQuad(tex, op, 0, 0, (float)s_width, (float)s_height, u0, v0, u1, v1, r, g, b);
}

// ---- zero-copy frames (GL_SCE_texture_resource) ----
// The decoder's frames can sit in write-combined GPU memory, which the CPU reads at ~44 MB/s. A texture whose descriptor points at that memory
// reads it on the GPU instead: the descriptor Piglet makes for a luminance texture is fetched once (glMapTextureResourceSCE), checked against
// the GCN fields (gnm_tex.hpp), and patched per frame with the plane's address, size and pitch (linear aligned tiling).
uint32_t s_zcTemplate[8];
bool s_zcReady = false;          // template fetched and recognised: the patch can be trusted
bool s_zcLogged = false;
uint64_t s_zcBlitUs = 0, s_zcHeldUs = 0, s_zcHeldMax = 0, s_zcFrames = 0, s_zcReleased = 0, s_zcStatSince = 0;
int s_zcSlowRun = 0;
bool s_zcTripped = false;        // the plane copy was too slow: the UI reopens the player without zero-copy (RenderZeroCopyTripped)
// The decoder's frame belongs to the GPU from the plane copies until this fence has signalled (RenderVideoFrameBusy polls it).
Fence *s_zcFence = nullptr;
uint64_t s_zcFenceUs = 0;
// Uploaded frames (copy path): per second, uploads and the waits on the ring's fences.
uint64_t s_vuFrames = 0, s_vuUploadUs = 0, s_vuFenceWaits = 0, s_vuFenceStalls = 0, s_vuStatSince = 0;

// The template: Piglet's own descriptor of a w x h luminance texture. False (and logged) if anything is off.
#ifdef HOST_SMOKE
// The host has no GL_SCE_texture_resource: the "decoder's memory" is uploaded into the wrapped textures, so the rest of the zero-copy path
// (plane quads into the render targets, orientation, formats) runs for real in the tests.
bool ZcFetchTemplate()
{
    return true;
}

void ZcPoint(GLuint tex, bool nearest, const uint8_t *mem, int pitch, int rows)
{
    BindTexture(tex);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, nearest ? GL_NEAREST : GL_LINEAR);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, nearest ? GL_NEAREST : GL_LINEAR);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, pitch, rows, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, mem);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}
#else
// The GL_SCE_texture_resource entry points (eglGetProcAddress only, they aren't exported): false if any is missing.
bool ResolveTextureResource()
{
    if (!gl.glTexImageResourceSCE && s_procResolver)
    {
        gl.glTexImageResourceSCE = (PfnTexImageResourceSCE)s_procResolver("glTexImageResourceSCE");
        gl.glMapTextureResourceSCE = (PfnMapTextureResourceSCE)s_procResolver("glMapTextureResourceSCE");
        gl.glUnmapTextureResourceSCE = (PfnUnmapTextureResourceSCE)s_procResolver("glUnmapTextureResourceSCE");
        LogFmt(LOG_INFO, "Video: eglGetProcAddress: glTexImageResourceSCE %p, glMapTextureResourceSCE %p, glUnmapTextureResourceSCE %p",
               (void *)gl.glTexImageResourceSCE, (void *)gl.glMapTextureResourceSCE, (void *)gl.glUnmapTextureResourceSCE);
    }
    return gl.glTexImageResourceSCE && gl.glMapTextureResourceSCE && gl.glUnmapTextureResourceSCE;
}

bool ZcFetchTemplate()
{
    if (s_zcReady)
        return true;
    if (!ResolveTextureResource())
    {
        s_videoWhy = "no texture resource entry points";
        return false;
    }
    const int kW = 64, kH = 32;
    GLuint t = LumTexture(kW, kH, false);
    if (!t)
        return false;
    BindTexture(t);
    uint32_t buf[8]; // the call wants exactly 32 bytes (*size == 0x20 on entry, else GL_INVALID_VALUE: seen in the module's code)
    memset(buf, 0, sizeof(buf));
    int size = 32;
    gl.glGetError();
    gl.glMapTextureResourceSCE(GL_TEXTURE_2D, buf, &size);
    GLenum err = gl.glGetError();
    gl.glUnmapTextureResourceSCE(GL_TEXTURE_2D);
    LogFmt(LOG_INFO, "Video: glMapTextureResourceSCE of a %dx%d luminance texture: size %d, GL error 0x%X, dwords %08X %08X %08X %08X %08X %08X %08X %08X",
           kW, kH, size, (unsigned)err, buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7]);
    GnmTexInfo info = GnmDecode(buf);
    LogFmt(LOG_INFO, "Video: that descriptor read as GCN: address 0x%llX, %dx%d, pitch %d, data format %d, number format %d, type %d, tiling %d, levels %d..%d",
           (unsigned long long)info.addr, info.width, info.height, info.pitch, info.dataFormat, info.numFormat, info.type, info.tiling, info.baseLevel,
           info.lastLevel);
    gl.glDeleteTextures(1, &t);
    s_boundTex = 0;
    s_texBytes -= (uint64_t)kW * kH;
    if (err != GL_NO_ERROR || size < 32 || !GnmLooksLike8BitTexture(buf, kW, kH))
    {
        s_videoWhy = "the texture descriptor isn't the one expected";
        LogFmt(LOG_WARN, "Video: zero-copy: the descriptor doesn't look like the GCN one expected (a %dx%d 8-bit texture): not used", kW, kH);
        return false;
    }
    memcpy(s_zcTemplate, buf, sizeof(s_zcTemplate));
    s_zcReady = true;
    return true;
}

#endif // HOST_SMOKE

// A GL texture without storage (the resource gives it its memory).
GLuint EmptyTexture(bool nearest)
{
    GLuint t = 0;
    gl.glGenTextures(1, &t);
    BindTexture(t);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, nearest ? GL_NEAREST : GL_LINEAR);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, nearest ? GL_NEAREST : GL_LINEAR);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

#ifndef HOST_SMOKE
// Points texture tex at width x height linear 8-bit texels at mem (rows pitch bytes apart).
void ZcPoint(GLuint tex, bool nearest, const uint8_t *mem, int pitch, int rows)
{
    uint32_t d[8];
    memcpy(d, s_zcTemplate, sizeof(d));
    GnmPatchLinear(d, (uint64_t)(uintptr_t)mem, pitch, rows, pitch);
    if (!s_zcLogged)
    {
        s_zcLogged = true;
        LogFmt(LOG_INFO, "Video: zero-copy descriptor for %p, %dx%d: %08X %08X %08X %08X %08X %08X %08X %08X", (const void *)mem, pitch, rows, d[0], d[1], d[2],
               d[3], d[4], d[5], d[6], d[7]);
    }
    BindTexture(tex);
    gl.glTexImageResourceSCE(GL_TEXTURE_2D, d, 32);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, nearest ? GL_NEAREST : GL_LINEAR);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, nearest ? GL_NEAREST : GL_LINEAR);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}
#endif // HOST_SMOKE

// GPU time of the plane copies with GL_EXT_disjoint_timer_query where the module has it (entry points through eglGetProcAddress): one query per plane,
// a ring of 8 harvested a few frames later; without it the log only has the fence latency ("held").
typedef void (*PfnGenQueries)(int, unsigned *);
typedef void (*PfnBeginQuery)(unsigned, unsigned);
typedef void (*PfnEndQuery)(unsigned);
typedef void (*PfnGetQueryui)(unsigned, unsigned, unsigned *);
typedef void (*PfnGetQueryui64)(unsigned, unsigned, uint64_t *);
struct ZcTimer
{
    int state = 0; // 0 untried, 1 on, -1 off
    PfnGenQueries gen = nullptr;
    PfnBeginQuery begin = nullptr;
    PfnEndQuery end = nullptr;
    PfnGetQueryui geti = nullptr;
    PfnGetQueryui64 get64 = nullptr;
    unsigned id[8];
    bool pending[8];
    int next = 0;
    uint64_t ns = 0, samples = 0, max = 0, disjoint = 0;
} s_zt;
const unsigned kTimeElapsedExt = 0x88BF, kQueryResultExt = 0x8866, kQueryAvailableExt = 0x8867, kGpuDisjointExt = 0x8FBB;

bool ZcTimerReady()
{
    if (s_zt.state != 0)
        return s_zt.state > 0;
    s_zt.state = -1;
    if (DownloadOptionString("avplayer_zc_timer") == "0" || !s_procResolver)
        return false;
    const char *ext = (const char *)gl.glGetString(GL_EXTENSIONS);
    if (!ext || !strstr(ext, "GL_EXT_disjoint_timer_query"))
    {
        LogFmt(LOG_INFO, "Video: no GL_EXT_disjoint_timer_query: plane-copy GPU time not measured (fence latency only)");
        return false;
    }
    s_zt.gen = (PfnGenQueries)s_procResolver("glGenQueriesEXT");
    s_zt.begin = (PfnBeginQuery)s_procResolver("glBeginQueryEXT");
    s_zt.end = (PfnEndQuery)s_procResolver("glEndQueryEXT");
    s_zt.geti = (PfnGetQueryui)s_procResolver("glGetQueryObjectuivEXT");
    s_zt.get64 = (PfnGetQueryui64)s_procResolver("glGetQueryObjectui64vEXT");
    if (!s_zt.gen || !s_zt.begin || !s_zt.end || !s_zt.geti || !s_zt.get64)
    {
        LogFmt(LOG_WARN, "Video: GL_EXT_disjoint_timer_query listed but entry points missing (gen %p begin %p end %p geti %p get64 %p)", (void *)s_zt.gen,
               (void *)s_zt.begin, (void *)s_zt.end, (void *)s_zt.geti, (void *)s_zt.get64);
        return false;
    }
    gl.glGetError();
    s_zt.gen(8, s_zt.id);
    if (gl.glGetError() != GL_NO_ERROR)
    {
        LogFmt(LOG_WARN, "Video: glGenQueriesEXT failed: plane-copy GPU time not measured");
        return false;
    }
    for (int i = 0; i < 8; i++)
        s_zt.pending[i] = false;
    s_zt.state = 1;
    LogFmt(LOG_INFO, "Video: plane-copy GPU time measured with GL_EXT_disjoint_timer_query");
    return true;
}

// Takes the results of the queries that have finished.
void ZcTimerHarvest()
{
    for (int i = 0; i < 8; i++)
    {
        if (!s_zt.pending[i])
            continue;
        unsigned avail = 0;
        s_zt.geti(s_zt.id[i], kQueryAvailableExt, &avail);
        if (!avail)
            continue;
        uint64_t ns = 0;
        s_zt.get64(s_zt.id[i], kQueryResultExt, &ns);
        s_zt.pending[i] = false;
        GLint disjoint = 0;
        gl.glGetIntegerv(kGpuDisjointExt, &disjoint);
        if (disjoint)
        {
            s_zt.disjoint++;
            continue;
        }
        s_zt.ns += ns;
        s_zt.samples++;
        s_zt.max = std::max<uint64_t>(s_zt.max, ns);
    }
}

bool ZcTimerBegin()
{
    if (!ZcTimerReady())
        return false;
    int i = s_zt.next;
    if (s_zt.pending[i])
        return false; // its result hasn't come yet: this plane isn't timed
    gl.glGetError();
    s_zt.begin(kTimeElapsedExt, s_zt.id[i]);
    if (gl.glGetError() != GL_NO_ERROR)
    {
        LogFmt(LOG_WARN, "Video: glBeginQueryEXT failed: plane-copy GPU time not measured");
        s_zt.state = -1;
        return false;
    }
    return true;
}

void ZcTimerEnd()
{
    int i = s_zt.next;
    s_zt.end(kTimeElapsedExt);
    s_zt.pending[i] = true;
    s_zt.next = (i + 1) % 8;
}

bool GpuVideoFrame(const uint8_t *y, const uint8_t *uv, int pitch, int alignedH, int w, int h, bool bt709, bool fullRange, bool zeroCopy)
{
    if (zeroCopy && s_gnmVideo)
        return GnmVideoFrame(y, uv, pitch, w, h, bt709, fullRange);
    if (!gl.glGenFramebuffers || !gl.glBindFramebuffer || !gl.glFramebufferTexture2D || !gl.glCheckFramebufferStatus ||
        !gl.glBlendEquation)
    {
        s_videoWhy = "render target functions missing";
        return false;
    }
    if (zeroCopy && s_zcTripped)
    {
        s_videoWhy = "zero-copy switched off: the plane copy was too slow";
        return false;
    }
    if (zeroCopy && s_zcFence && FenceCheck(s_zcFence, 50000000ull) == 0)
    {
        // The previous frame is still being read: the UI hands out a frame only after RenderVideoFrameBusy said no, so this is a bug or a hung GPU.
        s_videoWhy = "the previous decoder frame is still in use by the GPU after 50 ms";
        FenceDrop(s_zcFence);
        s_zcTripped = true;
        return false;
    }
    Flush();
    GLint prevFbo = 0;
    gl.glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    bool ok = true;
    if (zeroCopy && !ZcFetchTemplate())
    {
        gl.glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
        return false;
    }
    if (s_vgl.texW != pitch || s_vgl.texH != alignedH || s_vgl.w != w || s_vgl.h != h || s_vgl.zeroCopy != zeroCopy)
    {
        FreeVideoGl();
        s_vgl.zeroCopy = zeroCopy;
        s_vgl.texW = pitch;
        s_vgl.texH = alignedH;
        s_vgl.w = w;
        s_vgl.h = h;
        s_vgl.cw = (w + 1) / 2;
        s_vgl.ch = (h + 1) / 2;
        if (zeroCopy)
        {
            s_vgl.yw = EmptyTexture(true);
            s_vgl.uvw = EmptyTexture(true);
            // The targets of the plane copies, one pair per decoder frame in flight (up to avplayer_zc_ring, default 3); the first pair must fit,
            // the others only if the texture memory has room.
            int want = atoi(DownloadOptionString("avplayer_zc_ring").c_str());
            if (want < 1 || want > 3)
                want = 3;
            for (int i = 0; i < want; i++)
            {
                GLuint ty = 0, tu = 0, fy = 0, fu = 0;
                gl.glGetError();
                bool pair = Target(ty, fy, pitch, alignedH) && Target(tu, fu, pitch, alignedH / 2);
                if (pair)
                {
                    BindTexture(ty);
                    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                    BindTexture(tu);
                    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                    s_vgl.zy[i] = ty;
                    s_vgl.zuv[i] = tu;
                    s_vgl.zyFbo[i] = fy;
                    s_vgl.zuvFbo[i] = fu;
                    s_vgl.zcN = i + 1;
                    continue;
                }
                // Not all of the pair: free what exists (the first pair failing fails the conversion).
                GLuint drop[2] = {ty, tu}, dropF[2] = {fy, fu};
                for (GLuint t : drop)
                    if (t)
                        gl.glDeleteTextures(1, &t);
                for (GLuint f : dropF)
                    if (f && gl.glDeleteFramebuffers)
                        gl.glDeleteFramebuffers(1, &f);
                s_boundTex = 0;
                if (i > 0)
                    LogFmt(LOG_WARN, "Video: zero-copy: target pair %d refused: ring of %d", i + 1, i);
                break;
            }
            ok = s_vgl.zcN > 0;
            if (ok)
            {
                s_vgl.zcCur = s_vgl.zcN - 1; // the first frame goes into pair 0
                s_vgl.y = s_vgl.zy[s_vgl.zcCur];
                s_vgl.uv = s_vgl.zuv[s_vgl.zcCur];
                s_vgl.yFbo = s_vgl.zyFbo[s_vgl.zcCur];
                s_vgl.uvFbo = s_vgl.zuvFbo[s_vgl.zcCur];
            }
        }
        else
        {
            s_vgl.ringY[0] = LumTexture(pitch, alignedH, false);
            s_vgl.ringUv[0] = LumTexture(pitch, alignedH / 2, true);
            ok = s_vgl.ringY[0] && s_vgl.ringUv[0];
            s_vgl.ringSize = ok ? 1 : 0;
            if (ok)
            {
                // The second pair, if the texture memory has room for it (a failure leaves the ring at one pair, as before).
                gl.glGetError();
                GLuint y1 = LumTexture(pitch, alignedH, false), uv1 = LumTexture(pitch, alignedH / 2, true);
                GLenum err = gl.glGetError();
                if (err == GL_NO_ERROR && y1 && uv1)
                {
                    s_vgl.ringY[1] = y1;
                    s_vgl.ringUv[1] = uv1;
                    s_vgl.ringSize = 2;
                }
                else
                {
                    LogFmt(LOG_WARN, "Video: second Y/UV texture pair refused (GL error 0x%X, %llu MB of textures): one pair, no ring", (unsigned)err,
                           (unsigned long long)(s_texBytes >> 20));
                    GLuint drop[2] = {y1, uv1};
                    for (GLuint t : drop)
                        if (t)
                        {
                            gl.glDeleteTextures(1, &t);
                            s_texBytes -= (uint64_t)pitch * alignedH / (t == y1 ? 1 : 2);
                        }
                    s_boundTex = 0;
                }
                s_vgl.ring = s_vgl.ringSize - 1; // the first frame goes into pair 0
                s_vgl.y = s_vgl.ringY[s_vgl.ring];
                s_vgl.uv = s_vgl.ringUv[s_vgl.ring];
            }
        }
        ok = ok && Target(s_vgl.c, s_vgl.cFbo, s_vgl.cw, s_vgl.ch) && Target(s_vgl.p, s_vgl.pFbo, w, h) && Target(s_vgl.n, s_vgl.nFbo, w, h);
        LogFmt(ok ? LOG_INFO : LOG_WARN, "Video: GPU conversion targets for %dx%d (pitch %d, %d rows): %s (%llu MB of textures now)", w, h,
               pitch, alignedH, ok ? "ok" : "failed", (unsigned long long)(s_texBytes >> 20));
        if (!ok)
        {
            gl.glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
            FreeVideoGl();
            s_videoWhy = "render targets refused";
            return false;
        }
    }
    int key = (bt709 ? 1 : 0) + (fullRange ? 2 : 0);
    if (key != s_vgl.planKey)
    {
        s_vgl.plan = MakeYuvPlan(MakeYuvMatrix(bt709, fullRange));
        s_vgl.planKey = key;
    }
    uint64_t t0 = NowUs();
    if (zeroCopy)
    {
        // The planes are read once, by the GPU, out of the decoder's memory (wrapped as textures) into our own render-target textures: one
        // textured quad per plane (nearest, no blending, 1:1 pixels; glCopyTexSubImage2D from these textures took seconds per frame in Piglet).
        // Then a fence behind the copies (no glFinish, which waits for the whole queue and flushes the caches): the decoder's frame goes back
        // when RenderVideoFrameBusy sees it signalled, a frame later or at the vblank wait. The conversion passes below only read our copies
        // (the GPU runs commands in order, so the next frame's copy can't overtake the passes still reading them).
        if (s_vgl.zcN > 1)
        {
            s_vgl.zcCur = (s_vgl.zcCur + 1) % s_vgl.zcN;
            s_vgl.y = s_vgl.zy[s_vgl.zcCur];
            s_vgl.uv = s_vgl.zuv[s_vgl.zcCur];
            s_vgl.yFbo = s_vgl.zyFbo[s_vgl.zcCur];
            s_vgl.uvFbo = s_vgl.zuvFbo[s_vgl.zcCur];
        }
        ZcPoint(s_vgl.yw, true, y, pitch, alignedH);
        ZcPoint(s_vgl.uvw, true, uv, pitch, alignedH / 2);
        if (s_zt.state > 0)
            ZcTimerHarvest();
        int chromaRows = (h + 1) / 2;
        for (int plane = 0; plane < 2; plane++)
        {
            int rows = plane == 0 ? h : chromaRows, srcRows = plane == 0 ? alignedH : alignedH / 2;
            gl.glBindFramebuffer(GL_FRAMEBUFFER, plane == 0 ? s_vgl.yFbo : s_vgl.uvFbo);
            gl.glViewport(0, 0, w, rows);
            bool timed = ZcTimerBegin();
            // The quad's top is the target's last row: v runs from the plane's row `rows` down to 0, so target row r = plane row r (as if uploaded).
            FullQuad(plane == 0 ? s_vgl.yw : s_vgl.uvw, OP_REPLACE, 0, (float)rows / srcRows, (float)w / pitch, 0, 255, 255, 255);
            if (timed)
                ZcTimerEnd();
        }
        // VideoQuad draws at once: the fence goes behind the plane copies (and anything issued before them).
        s_zcFence = FenceNew(true);
        uint64_t b1 = NowUs();
        s_zcFenceUs = b1;
        s_zcBlitUs += b1 - t0;
        s_zcFrames++;
        if (!s_zcFence)
        {
            s_videoWhy = "no fence could be created for the decoder's frame";
            gl.glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
            return false;
        }
        if (b1 - s_zcStatSince >= 1000000)
        {
            if (s_zcStatSince && s_zcFrames)
            {
                char gpu[96] = "no GPU timer";
                if (s_zt.state > 0)
                    snprintf(gpu, sizeof(gpu), "plane-copy GPU time %.2f ms avg, %.2f max (%llu samples, %llu disjoint)",
                             s_zt.samples ? s_zt.ns / 1e6 / s_zt.samples : 0.0, s_zt.max / 1e6, (unsigned long long)s_zt.samples,
                             (unsigned long long)s_zt.disjoint);
                LogFmt(LOG_INFO, "Video: zero-copy (%s, ring of %d): %llu frames, issuing the plane copies %.2f ms; %s; %llu decoder frames given back, held %.1f ms avg, %.1f max",
                       FenceKindName(s_zcFence->kind), s_vgl.zcN, (unsigned long long)s_zcFrames, s_zcBlitUs / 1000.0 / s_zcFrames, gpu,
                       (unsigned long long)s_zcReleased, s_zcReleased ? s_zcHeldUs / 1000.0 / s_zcReleased : 0.0, s_zcHeldMax / 1000.0);
            }
            s_zcStatSince = b1;
            s_zcBlitUs = s_zcHeldUs = s_zcHeldMax = s_zcFrames = s_zcReleased = 0;
            s_zt.ns = s_zt.samples = s_zt.max = s_zt.disjoint = 0;
        }
    }
    else
    {
        // Next pair of the ring. Everything issued so far (the previous frame's draw among it) is behind a fence put on the pair we leave; the
        // pair we enter was left one frame ago: its fence should be signalled, else wait a little (the CPU is about to write into it).
        if (s_vgl.ringSize == 2)
        {
            int prev = s_vgl.ring, use = 1 - prev;
            FenceDrop(s_vgl.ringFence[prev]);
            s_vgl.ringFence[prev] = FenceNew(false);
            if (s_vgl.ringFence[use])
            {
                s_vuFenceWaits++;
                if (FenceCheck(s_vgl.ringFence[use], 0) == 0 && FenceCheck(s_vgl.ringFence[use], 8000000ull) == 0)
                {
                    s_vuFenceStalls++; // still queued after 8 ms: write anyway (a torn frame at worst)
                    FenceDrop(s_vgl.ringFence[use]);
                }
            }
            s_vgl.ring = use;
            s_vgl.y = s_vgl.ringY[use];
            s_vgl.uv = s_vgl.ringUv[use];
        }
        BindTexture(s_vgl.y);
        gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, pitch, alignedH, GL_LUMINANCE, GL_UNSIGNED_BYTE, y);
        BindTexture(s_vgl.uv);
        gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, pitch, alignedH / 2, GL_LUMINANCE, GL_UNSIGNED_BYTE, uv);
        gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        s_statUploads += 2;
        s_statUploadBytes += (uint64_t)pitch * alignedH * 3 / 2;
        uint64_t u1 = NowUs();
        s_vuFrames++;
        s_vuUploadUs += u1 - t0;
        if (u1 - s_vuStatSince >= 1000000)
        {
            if (s_vuStatSince && s_vuFrames)
                LogFmt(LOG_INFO, "Video: %llu frames uploaded (Y+UV, 2 calls) avg %.2f ms; ring of %d pairs: %llu fence checks, %llu stalls",
                       (unsigned long long)s_vuFrames, s_vuUploadUs / 1000.0 / s_vuFrames, s_vgl.ringSize, (unsigned long long)s_vuFenceWaits,
                       (unsigned long long)s_vuFenceStalls);
            s_vuStatSince = u1;
            s_vuFrames = s_vuUploadUs = s_vuFenceWaits = s_vuFenceStalls = 0;
        }
    }
    s_statUploadUs += NowUs() - t0;

    const YuvPlan &plan = s_vgl.plan;
    float wu, wv;
    WhiteUv(wu, wv);
    GLuint page = s_pages[s_white->page].id;
    // Stage 1, chroma size: C'. U is texel 2i of the interleaved row, V texel 2i + 1 (nearest sampling).
    gl.glBindFramebuffer(GL_FRAMEBUFFER, s_vgl.cFbo);
    gl.glViewport(0, 0, s_vgl.cw, s_vgl.ch);
    gl.glClearColor(plan.clear[0] / 255.0f, plan.clear[1] / 255.0f, plan.clear[2] / 255.0f, 1);
    gl.glClear(GL_COLOR_BUFFER_BIT);
    float span = 2.0f * s_vgl.cw / pitch, rows = (float)s_vgl.ch / (alignedH / 2);
    for (auto &pass : plan.chroma)
    {
        BlendOp op = pass.subtract ? OP_SUB : OP_ADD;
        if (pass.src == YUV_SRC_WHITE)
            FullQuad(page, op, wu, wv, wu, wv, pass.c[0], pass.c[1], pass.c[2]);
        else
        {
            float u0 = (pass.src == YUV_SRC_U ? -0.5f : 0.5f) / pitch;
            FullQuad(s_vgl.uv, op, u0, 0, u0 + span, rows, pass.c[0], pass.c[1], pass.c[2]);
        }
    }
    // Stage 2, full size: P = C' + yk*Y - pc, N = pc - C' - yk*Y (clamped at 0 by the target). Render targets come
    // out upside down against uploaded textures: their v runs from 1 (top) down.
    float cu = (float)w / (2 * s_vgl.cw), cv = 1.0f - (float)h / (2 * s_vgl.ch);
    float yu = (float)w / pitch, yv = (float)h / alignedH;
    gl.glViewport(0, 0, w, h);
    gl.glBindFramebuffer(GL_FRAMEBUFFER, s_vgl.pFbo);
    gl.glClearColor(0, 0, 0, 1);
    gl.glClear(GL_COLOR_BUFFER_BIT);
    FullQuad(s_vgl.c, OP_ADD, 0, 1, cu, cv, 255, 255, 255);
    if (plan.yk)
        FullQuad(s_vgl.y, OP_ADD, 0, 0, yu, yv, plan.yk, plan.yk, plan.yk);
    FullQuad(page, OP_SUB, wu, wv, wu, wv, plan.pc, plan.pc, plan.pc);
    gl.glBindFramebuffer(GL_FRAMEBUFFER, s_vgl.nFbo);
    gl.glClearColor(plan.pc / 255.0f, plan.pc / 255.0f, plan.pc / 255.0f, 1);
    gl.glClear(GL_COLOR_BUFFER_BIT);
    FullQuad(s_vgl.c, OP_SUB, 0, 1, cu, cv, 255, 255, 255);
    if (plan.yk)
        FullQuad(s_vgl.y, OP_SUB, 0, 0, yu, yv, plan.yk, plan.yk, plan.yk);

    gl.glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
    gl.glViewport(0, 0, s_width, s_height);
    GLenum err = gl.glGetError();
    if (err != GL_NO_ERROR)
    {
        char b[64];
        snprintf(b, sizeof(b), "GL error 0x%X in the passes", err);
        s_videoWhy = b;
        FreeVideoGl();
        return false;
    }
    s_vgl.have = true;
    return true;
}

bool CpuVideoFrame(SDL_Renderer *r, const uint8_t *y, const uint8_t *uv, int pitch, int w, int h, bool bt709, bool fullRange)
{
    if (!s_videoTex || s_videoTexW != w || s_videoTexH != h)
    {
        if (s_videoTex)
            RDestroyTexture(s_videoTex);
        s_videoTex = RCreateTexture(r, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, w, h);
        s_videoTexW = w;
        s_videoTexH = h;
        if (!s_videoTex)
            return false;
    }
    s_videoRgba.resize((size_t)w * h * 4);
    Nv12ToRgba(MakeYuvMatrix(bt709, fullRange), y, uv, pitch, w, h, s_videoRgba.data(), w * 4);
    return RUpdateTexture(s_videoTex, nullptr, s_videoRgba.data(), w * 4) == 0;
}
} // namespace

bool RenderVideoFrame(SDL_Renderer *r, const uint8_t *y, const uint8_t *uv, int pitch, int alignedH, int w, int h, bool bt709,
                      bool fullRange, bool zeroCopy)
{
    if (!y || !uv || w <= 0 || h <= 0 || w > 4096 || h > 2304 || pitch < w || pitch > 8192 || alignedH < h)
        return false;
    if (s_videoFrames == 0)
        LogFmt(LOG_INFO, "Video: first frame to the renderer: %dx%d, pitch %d, %d rows, %s, %s range (%s%s)", w, h, pitch, alignedH,
               bt709 ? "BT.709" : "BT.601", fullRange ? "full" : "limited", r == s_gpuR && !s_videoCpu ? "GPU passes" : "CPU",
               zeroCopy ? ", frame memory read by the GPU, no copy" : "");
    if (s_videoFrames == 0)
        s_oomLogged = false; // the first failure of this player shows in the log
    if (r == s_gpuR && !s_videoCpu && !s_videoGuardChecked)
    {
        s_videoGuardChecked = true;
#ifndef HOST_SMOKE
        if (access(kVideoMarker, F_OK) == 0)
        {
            s_videoCpu = true;
            s_videoWhy = "the GPU conversion stopped the app last time";
            LogFmt(LOG_WARN, "Video: %s: converting on the CPU (delete %s to try the GPU again)", s_videoWhy.c_str(), kVideoMarker);
        }
        else
        {
            FILE *m = fopen(kVideoMarker, "w");
            if (m)
            {
                fprintf(m, "video GPU conversion in progress zc=%d\n", zeroCopy ? 1 : 0);
                fclose(m);
                s_videoGuardPending = true;
            }
        }
#endif
    }
    if (r == s_gpuR && !s_videoCpu)
    {
        if (s_videoFrames == 0)
            LogStep("video: GPU conversion of the first frame");
        bool ok = GpuVideoFrame(y, uv, pitch, alignedH, w, h, bt709, fullRange, zeroCopy);
        if (s_videoFrames == 0)
            LogFmt(LOG_INFO, "Video: first frame converted by the GPU passes: %s", ok ? "ok" : s_videoWhy.c_str());
        if (!ok && zeroCopy && s_gnmVideo)
            s_zcTripped = true; // GNM path: never the CPU copy out of WC_GARLIC (70 ms a frame); the UI reopens the player on the copy path
        if (!ok && zeroCopy && s_zcTripped)
            return false; // the UI reopens the player without zero-copy
        if (!ok && zeroCopy)
        {
            // The frame is in memory the CPU reads at ~44 MB/s: copy it out with streaming loads (slow, but a picture) and convert on the CPU.
            LogFmt(LOG_WARN, "Video: zero-copy conversion failed (%s): copying the frames out and converting on the CPU", s_videoWhy.c_str());
            s_videoCpu = true;
            VideoGuardClear();
            s_zcStage.resize((size_t)pitch * alignedH * 3 / 2);
            StreamCopy(s_zcStage.data(), y, s_zcStage.size());
            bool cpuOk = CpuVideoFrame(r, s_zcStage.data(), s_zcStage.data() + (size_t)pitch * alignedH, pitch, w, h, bt709, fullRange);
            s_videoFrames++;
            return cpuOk;
        }
        if (ok)
        {
            s_videoFrames++;
            if (++s_videoGpuFrames == 20)
                VideoGuardClear();
            return true;
        }
        s_videoCpu = true;
        VideoGuardClear();
        LogFmt(LOG_WARN, "Video: GPU conversion unavailable (%s): converting on the CPU", s_videoWhy.c_str());
    }
    if (s_videoFrames == 0)
        LogStep("video: CPU conversion of the first frame");
    if (zeroCopy)
    {
        s_zcStage.resize((size_t)pitch * alignedH * 3 / 2);
        StreamCopy(s_zcStage.data(), y, s_zcStage.size());
        y = s_zcStage.data();
        uv = y + (size_t)pitch * alignedH;
    }
    bool ok = CpuVideoFrame(r, y, uv, pitch, w, h, bt709, fullRange);
    s_videoFrames++;
    return ok;
}

void RenderVideoDraw(SDL_Renderer *r, const SDL_Rect &dst)
{
    if (s_videoDraws++ == 0)
    {
        LogStep("video: first draw");
        LogFmt(LOG_INFO, "Video: first draw to %d,%d %dx%d (%s)", dst.x, dst.y, dst.w, dst.h, r == s_gpuR && !s_videoCpu ? "GPU passes" : "CPU");
    }
    if (r == s_gpuR && !s_videoCpu && s_gnmVideo)
    {
        // Shows the newest finished conversion without waiting (one frame of latency); only the very first one (and the synchronous mode,
        // avplayer_gnm_sync=1) waits for it, so the self-test reads back the converted frame.
        GnmPromote(GnmDrawWaitUs());
        GLuint shown = GnmShownTexture();
        if (shown)
            VideoQuad(shown, OP_REPLACE, (float)dst.x, (float)dst.y, (float)(dst.x + dst.w), (float)(dst.y + dst.h), 0, 0, 1, 1, 255, 255, 255);
        return;
    }
    if (r == s_gpuR && !s_videoCpu && s_vgl.have)
    {
        float x0 = (float)dst.x, y0 = (float)dst.y, x1 = (float)(dst.x + dst.w), y1 = (float)(dst.y + dst.h);
        VideoQuad(s_vgl.y, OP_REPLACE, x0, y0, x1, y1, 0, 0, (float)s_vgl.w / s_vgl.texW, (float)s_vgl.h / s_vgl.texH, 255, 255, 255);
        for (int i = 0; i < 2; i++)
            VideoQuad(s_vgl.p, OP_ADD, x0, y0, x1, y1, 0, 1, 1, 0, 255, 255, 255);
        for (int i = 0; i < 2; i++)
            VideoQuad(s_vgl.n, OP_SUB, x0, y0, x1, y1, 0, 1, 1, 0, 255, 255, 255);
        return;
    }
    if (s_videoTex)
        RRenderCopy(r, s_videoTex, nullptr, &dst);
}

// Called when a trailer opens: a marker from an older build, or from a zero-copy run that stopped the app, is removed (the first would force the
// CPU converter for good). True when it was a zero-copy run: zero-copy is not to be tried again. A marker of a plain GPU conversion stays.
bool RenderVideoMarkerCleanup()
{
#ifndef HOST_SMOKE
    char buf[96] = {0};
    FILE *m = fopen(kVideoMarker, "r");
    if (!m)
        return false;
    size_t n = fread(buf, 1, sizeof(buf) - 1, m);
    fclose(m);
    buf[n] = 0;
    if (strstr(buf, "zc=0"))
        return false;
    bool zc = strstr(buf, "zc=1") != nullptr;
    unlink(kVideoMarker);
    LogFmt(LOG_WARN, "Video: removed a stale GPU marker (%s)", zc ? "a zero-copy run stopped the app: zero-copy off" : "from an older build");
    return zc;
#else
    return false;
#endif
}

bool RenderZeroCopyTripped()
{
    return s_zcTripped;
}

void RenderSetEglSync(void *display, void *create, void *wait, void *destroy)
{
    s_eglDpy = display;
    s_eglCreateSync = (PfnEglCreateSync)create;
    s_eglClientWait = (PfnEglClientWaitSync)wait;
    s_eglDestroySync = (PfnEglDestroySync)destroy;
}

// The GPU's read of a zero-copy decoder frame (the plane copies) is behind a fence: true while it hasn't signalled (poll once a frame, or at the
// vblank wait), false when the frame can go back to the decoder (or none is held).
bool RenderVideoFrameBusy()
{
    // avplayer_gnm_early=1: the decoder's frame goes back as soon as its conversion is submitted (the decoder reuses a buffer frames later;
    // the conversion reads it within ~1 ms), so the decoder never waits on our GPU work.
    if (s_gnmVideo && GnmEarly())
    {
        GnmPromote(0);
        return false;
    }
    if (s_gnmVideo)
        return !GnmPromote(0);
    if (!s_zcFence)
        return false;
    int r = FenceCheck(s_zcFence, 0);
    uint64_t held = NowUs() - s_zcFenceUs;
    if (r == 0)
    {
        if (held < 2000000)
            return true;
        LogFmt(LOG_WARN, "Video: zero-copy: the GPU hasn't finished reading the decoder's frame after %.0f ms: giving it back, zero-copy off", held / 1000.0);
        FenceDrop(s_zcFence);
        s_zcTripped = true;
        return false;
    }
    s_zcReleased++;
    s_zcHeldUs += held;
    s_zcHeldMax = std::max<uint64_t>(s_zcHeldMax, held);
    if (r < 0)
    {
        LogFmt(LOG_WARN, "Video: zero-copy: the fence wait failed: zero-copy off");
        s_zcTripped = true;
        return false;
    }
    // A frame the GPU keeps this long means Piglet reads the decoder's memory some slow way (the plane copy took seconds in the glCopyTexSubImage2D
    // version): stop using zero-copy for the session. (The UI's own frame time is in the hold too, hence the margin.)
    s_zcSlowRun = held > 150000 ? s_zcSlowRun + 1 : 0;
    if (s_zcSlowRun >= 2 || held > 500000)
    {
        LogFmt(LOG_WARN, "Video: zero-copy: the GPU held the decoder's frame %.1f ms: zero-copy off for this session", held / 1000.0);
        s_zcTripped = true;
    }
    return false;
}

// Before the decoder's memory goes away: waits (up to timeoutMs) for the GPU to be done with the frame it holds.
void RenderVideoFrameWait(int timeoutMs)
{
    if (s_gnmVideo && !GnmPromote((uint64_t)timeoutMs * 1000))
        LogFmt(LOG_WARN, "Video: GNM: the conversion still reads the decoder's frame after %d ms", timeoutMs);
    if (s_zcFence && FenceCheck(s_zcFence, (uint64_t)timeoutMs * 1000000ull, true) == 0)
    {
        LogFmt(LOG_WARN, "Video: zero-copy: the GPU still reads the decoder's frame after %d ms", timeoutMs);
        FenceDrop(s_zcFence);
    }
    s_zcFence = nullptr;
}

void RenderVideoRelease()
{
    RenderVideoFrameWait(200);
    VideoGuardClear(); // the player closed cleanly
    s_videoGuardChecked = false;
    s_videoGpuFrames = s_videoFrames = s_videoDraws = 0;
    if (s_gpuR && (s_vgl.y || s_vgl.c))
        FreeVideoGl();
    if (s_videoTex)
        RDestroyTexture(s_videoTex);
    s_videoTex = nullptr;
    s_videoTexW = s_videoTexH = 0;
    std::vector<uint8_t>().swap(s_videoRgba);
}

std::string RenderVideoPath()
{
    return s_videoCpu || !s_gpuR ? "CPU" + (s_videoWhy.empty() ? std::string() : " (" + s_videoWhy + ")") : "GPU passes";
}

int RenderVideoSelfTest(SDL_Renderer *r)
{
    if (r != s_gpuR)
        return -1;
    // 8x4 blocks of 8x8 pixels, each a constant colour: interiors are compared (chroma upsampling only blurs the edges).
    const int bw = 8, w = 64, h = 32, pitch = 64;
    std::vector<uint8_t> yp((size_t)pitch * h), uvp((size_t)pitch * h / 2);
    int ys[32], us[32], vs[32];
    for (int b = 0; b < 32; b++)
    {
        ys[b] = 16 + (b * 53) % 220;
        us[b] = 16 + (b * 97 + 40) % 225;
        vs[b] = 16 + (b * 61 + 100) % 225;
    }
    ys[0] = 235, us[0] = vs[0] = 128; // white
    ys[1] = 16, us[1] = vs[1] = 128;  // black
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
        {
            int b = (y / bw) * (w / bw) + x / bw;
            yp[(size_t)y * pitch + x] = (uint8_t)ys[b];
            if (y % 2 == 0 && x % 2 == 0)
            {
                uvp[(size_t)(y / 2) * pitch + x] = (uint8_t)us[b];
                uvp[(size_t)(y / 2) * pitch + x + 1] = (uint8_t)vs[b];
            }
        }
    int worst = 0;
    for (int bt709 = 0; bt709 < 2; bt709++)
    {
        if (!GpuVideoFrame(yp.data(), uvp.data(), pitch, h, w, h, bt709 != 0, false, false))
            return -1;
        RenderGlBeginFrame();
        SDL_Rect dst = {0, 0, w, h};
        RenderVideoDraw(r, dst);
        std::vector<uint8_t> px((size_t)w * h * 4);
        gl.glReadPixels(0, s_height - h, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        YuvMatrix m = MakeYuvMatrix(bt709 != 0, false);
        for (int b = 0; b < 32; b++)
        {
            int ref[3];
            YuvToRgb(m, ys[b], us[b], vs[b], ref);
            int cx = (b % (w / bw)) * bw + bw / 2, cy = (b / (w / bw)) * bw + bw / 2;
            const uint8_t *p = &px[((size_t)(h - 1 - cy) * w + cx) * 4]; // read back bottom-up
            for (int c = 0; c < 3; c++)
            {
                int d = abs((int)p[c] - ref[c]);
                if (d > worst)
                    worst = d;
            }
        }
    }
    FreeVideoGl();
    s_videoDraws = 0;
    RenderGlBeginFrame();
    return worst;
}

// The same test with the planes in memory the caller made (direct memory the GPU reads; write-combined for the zero-copy case): the converted
// blocks are compared with the formula, so the whole chain (descriptor patch, linear tiling, formats, swizzle, address) is checked.
// -1 when the zero-copy path can't be set up. yMem / uvMem: pitch x 32 and pitch x 16 bytes, writable.
int RenderVideoSelfTestZeroCopy(SDL_Renderer *r, uint8_t *yMem, uint8_t *uvMem, int pitch)
{
    if (r != s_gpuR)
        return -1;
    // 8x4 blocks of 8x8 pixels, each a constant colour: interiors are compared (chroma upsampling only blurs the edges).
    const int bw = 8, w = 64, h = 32;
    uint8_t *yp = yMem, *uvp = uvMem;
    int ys[32], us[32], vs[32];
    for (int b = 0; b < 32; b++)
    {
        ys[b] = 16 + (b * 53) % 220;
        us[b] = 16 + (b * 97 + 40) % 225;
        vs[b] = 16 + (b * 61 + 100) % 225;
    }
    ys[0] = 235, us[0] = vs[0] = 128; // white
    ys[1] = 16, us[1] = vs[1] = 128;  // black
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
        {
            int b = (y / bw) * (w / bw) + x / bw;
            yp[(size_t)y * pitch + x] = (uint8_t)ys[b];
            if (y % 2 == 0 && x % 2 == 0)
            {
                uvp[(size_t)(y / 2) * pitch + x] = (uint8_t)us[b];
                uvp[(size_t)(y / 2) * pitch + x + 1] = (uint8_t)vs[b];
            }
        }
    _mm_sfence(); // the writes to write-combined memory are out before the GPU reads them
    int worst = 0;
    for (int bt709 = s_gnmVideo ? 1 : 0; bt709 < 2; bt709++) // the GNM shader is BT.709 only
    {
        if (!GpuVideoFrame(yp, uvp, pitch, h, w, h, bt709 != 0, false, true))
        {
            LogFmt(LOG_WARN, "Video: zero-copy self-test: %s", s_videoWhy.c_str());
            return -1;
        }
        if (s_zcFence && s_zcFence->kind == FK_EGL)
        {
            // Commands were issued but not submitted: a scene sync that already says "done" doesn't track the GPU.
            if (FenceCheck(s_zcFence, 0) == 1)
            {
                LogFmt(LOG_WARN, "Video: zero-copy self-test: the EGL scene sync was done before anything was submitted: using the timed hold");
                s_eglDemoted = true;
            }
        }
        RenderGlBeginFrame();
        SDL_Rect dst = {0, 0, w, h};
        RenderVideoDraw(r, dst);
        std::vector<uint8_t> px((size_t)w * h * 4);
        gl.glReadPixels(0, s_height - h, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        // The decoder's frame must come back through its fence (the way the player polls it), well before a second. A scene sync that says "done"
        // before anything was submitted, or never says it, is no fence: the zero-copy frames then use the timed hold.
        bool released = false;
        for (int i = 0; i < 1000 && !released; i++)
        {
            if (s_zcFence && s_zcFence->kind == FK_EGL && i == 3)
                FenceCheck(s_zcFence, 0, true); // one with the flush bit: what the player's close does
            released = !RenderVideoFrameBusy();
            if (!released)
                usleep(1000);
        }
        if (!released && s_zcFence && s_zcFence->kind == FK_EGL)
        {
            LogFmt(LOG_WARN, "Video: zero-copy self-test: the EGL scene sync never signalled: using the timed hold");
            s_eglDemoted = true;
            FenceDrop(s_zcFence);
            released = true;
        }
        if (!released)
        {
            printf("zero-copy self-test: the fence of the plane copies never signalled\n");
            return -1;
        }
        YuvMatrix m = MakeYuvMatrix(bt709 != 0, false);
        for (int b = 0; b < 32; b++)
        {
            int ref[3];
            YuvToRgb(m, ys[b], us[b], vs[b], ref);
            int cx = (b % (w / bw)) * bw + bw / 2, cy = (b / (w / bw)) * bw + bw / 2;
            const uint8_t *p = &px[((size_t)(h - 1 - cy) * w + cx) * 4]; // read back bottom-up
            for (int c = 0; c < 3; c++)
            {
                int d = abs((int)p[c] - ref[c]);
                if (d > worst)
                    worst = d;
            }
        }
    }
    RenderVideoFrameWait(1000);
    FreeVideoGl();
    s_videoDraws = 0;
    RenderGlBeginFrame();
    return worst;
}


// ---- GNM test (gnm_video.cpp): Piglet samples RGBA memory that GnmDriver wrote ----
namespace
{
#ifdef HOST_SMOKE
// The host has no GL_SCE_texture_resource: the memory is uploaded, so the draw and the read-back still run.
bool GnmWrapRgba(GLuint tex, const void *mem, int w, int h, int /*pitch*/)
{
    BindTexture(tex);
    gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, mem);
    return true;
}
#else
uint32_t s_rgbaTemplate[8];
bool s_rgbaReady = false;

// Points tex at w x h linear RGBA texels at mem (rows pitch texels apart), with a descriptor patched from Piglet's own for an RGBA texture.
bool GnmWrapRgba(GLuint tex, const void *mem, int w, int h, int pitch)
{
    if (!s_rgbaReady)
    {
        if (!ResolveTextureResource())
        {
            LogFmt(LOG_WARN, "GNM test: no texture resource entry points in Piglet");
            return false;
        }
        const int kW = 64, kH = 32;
        GLuint t = EmptyTexture(true);
        gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kW, kH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        uint32_t buf[8]; // exactly 32 bytes (see ZcFetchTemplate)
        memset(buf, 0, sizeof(buf));
        int size = 32;
        gl.glGetError();
        gl.glMapTextureResourceSCE(GL_TEXTURE_2D, buf, &size);
        GLenum err = gl.glGetError();
        gl.glUnmapTextureResourceSCE(GL_TEXTURE_2D);
        gl.glDeleteTextures(1, &t);
        s_boundTex = 0;
        GnmTexInfo info = GnmDecode(buf);
        LogFmt(LOG_INFO, "GNM test: Piglet's descriptor of a %dx%d RGBA texture: GL error 0x%X, %08X %08X %08X %08X %08X %08X %08X %08X "
                         "(format %d/%d, type %d, tiling %d)",
               kW, kH, (unsigned)err, buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7], info.dataFormat, info.numFormat, info.type,
               info.tiling);
        if (err != GL_NO_ERROR || size < 32 || !GnmLooksLikeRgba8Texture(buf, kW, kH))
        {
            LogFmt(LOG_WARN, "GNM test: that isn't the 8_8_8_8 2D descriptor expected: Piglet can't sample the GNM memory");
            return false;
        }
        memcpy(s_rgbaTemplate, buf, sizeof(buf));
        s_rgbaReady = true;
    }
    uint32_t d[8];
    memcpy(d, s_rgbaTemplate, sizeof(d));
    GnmPatchLinear(d, (uint64_t)(uintptr_t)mem, w, h, pitch);
    BindTexture(tex);
    gl.glTexImageResourceSCE(GL_TEXTURE_2D, d, 32);
    return true;
}
#endif // HOST_SMOKE

GLuint s_gnmShowTex = 0;
} // namespace

int RenderGnmTextureCheck(SDL_Renderer *r, const void *mem, int w, int h, const SDL_Rect *show)
{
    if (r != s_gpuR)
        return -1;
    if (s_gnmShowTex)
    {
        gl.glDeleteTextures(1, &s_gnmShowTex);
        s_gnmShowTex = 0;
        s_boundTex = 0;
    }
    GLuint t = EmptyTexture(true);
    if (!GnmWrapRgba(t, mem, w, h, w))
    {
        gl.glDeleteTextures(1, &t);
        s_boundTex = 0;
        return -1;
    }
    // Drawn 1:1 at the top left, nearest: every texel must come back as it is in memory.
    RenderGlBeginFrame();
    gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    VideoQuad(t, OP_REPLACE, 0, 0, (float)w, (float)h, 0, 0, 1, 1, 255, 255, 255);
    std::vector<uint8_t> px((size_t)w * h * 4);
    gl.glReadPixels(0, s_height - h, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    std::vector<uint8_t> want((size_t)w * h * 4);
    memcpy(want.data(), mem, want.size()); // one pass over the (write-combined) memory
    int worst = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
        {
            const uint8_t *p = &px[((size_t)(h - 1 - y) * w + x) * 4], *q = &want[((size_t)y * w + x) * 4];
            for (int c = 0; c < 3; c++)
                worst = std::max(worst, abs((int)p[c] - (int)q[c]));
        }
    RenderGlBeginFrame();
    if (show)
    {
        // Left in the frame for the caller to present; the texture lives until the next call (or RenderGnmTextureDrop).
        VideoQuad(t, OP_REPLACE, (float)show->x, (float)show->y, (float)(show->x + show->w), (float)(show->y + show->h), 0, 0, 1, 1, 255, 255,
                  255);
        s_gnmShowTex = t;
    }
    else
    {
        gl.glDeleteTextures(1, &t);
        s_boundTex = 0;
    }
    return worst;
}

// GNM stress test (gnm_test=6|7): w x h RGBA at mem (rows pitch texels) drawn into dst through a texture wrapped once per address (4 kept).
bool RenderGnmShow(SDL_Renderer *r, const void *mem, int w, int h, int pitch, const SDL_Rect &dst)
{
    static const void *s_mem[4];
    static GLuint s_tex[4];
    static int s_n = 0;
    if (r != s_gpuR)
        return false;
    int i = 0;
    while (i < s_n && s_mem[i] != mem)
        i++;
    if (i == s_n)
    {
        if (s_n == 4)
            return false;
        GLuint t = EmptyTexture(false);
        if (!GnmWrapRgba(t, mem, w, h, pitch))
        {
            gl.glDeleteTextures(1, &t);
            s_boundTex = 0;
            return false;
        }
        s_mem[s_n] = mem;
        s_tex[s_n++] = t;
    }
    VideoQuad(s_tex[i], OP_REPLACE, (float)dst.x, (float)dst.y, (float)(dst.x + dst.w), (float)(dst.y + dst.h), 0, 0, 1, 1, 255, 255, 255);
    return true;
}

void RenderGnmTextureDrop()
{
    if (s_gnmShowTex)
    {
        gl.glDeleteTextures(1, &s_gnmShowTex);
        s_gnmShowTex = 0;
        s_boundTex = 0;
    }
}

// ---- trailer frames converted by GnmDriver (avplayer_zerocopy=2, gnm_video.cpp) ----
// Per decoder frame: one GNM submit converts it into the next of 3 RGBA targets (memory GNM owns, wrapped once as textures); the decoder's
// frame goes back when the submit's end-of-pipe label is written (RenderVideoFrameBusy), and the draw shows the newest finished target.
namespace
{
struct GnmVid
{
    GLuint tex[3] = {0, 0, 0};
    int w = 0, h = 0, next = 0, pending = -1, shown = -1;
    uint64_t statSince = 0, conversions = 0, gpuUs = 0, gpuMax = 0, latUs = 0, latMax = 0, drawWaits = 0, drawWaitMax = 0;
    bool loggedRange = false;
    int prev = -1;     // the target shown before the current one (the compositor may still be reading it)
    bool early = false; // avplayer_gnm_early=1
    bool sync = true; // avplayer_gnm_sync=0 (RenderSetGnmVideo) overlaps; synchronous played the whole BioShock, overlapped stalled the GPU
    const uint8_t *addrs[16];
    int nAddrs = 0;
} s_gv;

bool GnmEarly()
{
    return s_gv.early;
}

uint64_t GnmDrawWaitUs()
{
    return s_gv.sync || s_gv.shown < 0 ? 20000 : 0;
}

GLuint GnmShownTexture()
{
    return s_gv.shown >= 0 ? s_gv.tex[s_gv.shown] : 0;
}

void GnmVideoFree()
{
    for (GLuint &t : s_gv.tex)
        if (t)
        {
            gl.glDeleteTextures(1, &t);
            t = 0;
        }
    s_boundTex = 0;
    s_gv.w = s_gv.h = 0;
    s_gv.shown = s_gv.prev = -1;
}

#ifdef HOST_SMOKE
bool GnmVideoFrame(const uint8_t *, const uint8_t *, int, int, int, bool, bool)
{
    s_videoWhy = "no GnmDriver on the host";
    return false;
}

bool GnmPromote(uint64_t)
{
    return true;
}
#else
// The pending conversion, if any, becomes the shown one once done (waiting up to waitUs). True when nothing is pending any more.
bool GnmPromote(uint64_t waitUs)
{
    if (s_gv.pending < 0)
        return true;
    uint64_t gpu = 0, lat = 0, t0 = NowUs();
    int d;
    while ((d = GnmVideoDone(s_gv.pending, &gpu, &lat)) == 0 && NowUs() - t0 < waitUs)
        usleep(100);
    if (waitUs && NowUs() - t0 > 200)
    {
        s_gv.drawWaits++;
        s_gv.drawWaitMax = std::max<uint64_t>(s_gv.drawWaitMax, NowUs() - t0);
    }
    if (d == 0)
    {
        if (lat < 300000)
            return false;
        // (Normally ~2 ms.) The UI reopens the player on the copy path (RenderZeroCopyTripped).
        LogFmt(LOG_WARN, "Video: GNM: a conversion isn't done after 300 ms: giving the frame back, GNM conversion off");
        GnmVideoLogLabels("300 ms");
        s_gv.pending = -1;
        s_zcTripped = true;
        return true;
    }
    int slot = s_gv.pending;
    s_gv.pending = -1;
    if (!s_gv.tex[slot])
    {
        s_gv.tex[slot] = EmptyTexture(false);
        if (!GnmWrapRgba(s_gv.tex[slot], GnmVideoTarget(slot), s_gv.w, s_gv.h, GnmVideoPitch(s_gv.w)))
        {
            gl.glDeleteTextures(1, &s_gv.tex[slot]);
            s_gv.tex[slot] = 0;
            s_boundTex = 0;
            LogFmt(LOG_WARN, "Video: GNM: target %d can't be wrapped as a texture: GNM conversion off", slot);
            s_zcTripped = true;
            return true;
        }
        LogFmt(LOG_INFO, "Video: GNM: target %d wrapped as a texture after its first conversion", slot);
    }
    s_gv.prev = s_gv.shown;
    s_gv.shown = slot;
    s_gv.conversions++;
    s_gv.gpuUs += gpu;
    s_gv.gpuMax = std::max(s_gv.gpuMax, gpu);
    s_gv.latUs += lat;
    s_gv.latMax = std::max(s_gv.latMax, lat);
    uint64_t now = NowUs();
    if (!s_gv.statSince)
        s_gv.statSince = now;
    if (now - s_gv.statSince >= 1000000)
    {
        uint64_t n = std::max<uint64_t>(s_gv.conversions, 1);
        LogFmt(LOG_INFO, "Video: GNM: %llu conversions in %.1f s, GPU %.2f ms avg / %.2f max, submit-to-done %.2f ms avg / %.2f max, draw waits %llu (max %.2f ms)",
               (unsigned long long)s_gv.conversions, (now - s_gv.statSince) / 1e6, s_gv.gpuUs / 1000.0 / n, s_gv.gpuMax / 1000.0,
               s_gv.latUs / 1000.0 / n, s_gv.latMax / 1000.0, (unsigned long long)s_gv.drawWaits, s_gv.drawWaitMax / 1000.0);
        s_gv.statSince = now;
        s_gv.conversions = s_gv.gpuUs = s_gv.gpuMax = s_gv.latUs = s_gv.latMax = s_gv.drawWaits = s_gv.drawWaitMax = 0;
    }
    return true;
}

bool GnmVideoFrame(const uint8_t *y, const uint8_t *uv, int pitch, int w, int h, bool bt709, bool fullRange)
{
    if (s_zcTripped)
    {
        s_videoWhy = "GNM conversion switched off";
        return false;
    }
    if ((!bt709 || fullRange) && !s_gv.loggedRange)
    {
        s_gv.loggedRange = true;
        LogFmt(LOG_INFO, "Video: GNM: the frames are %s %s range (the compute conversion uses that matrix)",
               bt709 ? "BT.709" : "BT.601", fullRange ? "full" : "limited");
    }
    if (!GnmPromote(200000))
    {
        s_videoWhy = "the previous GNM conversion is still running after 200 ms";
        GnmVideoLogLabels(s_videoWhy.c_str());
        return false;
    }
    if (s_gv.w != w || s_gv.h != h)
    {
        // Each target is wrapped as a texture only after GNM's first conversion into it is done (GnmPromote): in the console runs that hung,
        // Piglet had wrapped (and the compositor touched) the target before GNM drew into it; the passing tests always wrapped afterwards.
        Flush();
        GnmVideoFree();
        s_gv.w = w, s_gv.h = h;
        s_gv.next = 0;
        LogFmt(LOG_INFO, "Video: GNM: RGBA targets %dx%d (pitch %d), %s", w, h, GnmVideoPitch(w),
               s_gv.sync ? "each conversion waited for before Piglet goes on" : "conversions overlap Piglet's work");
    }
    // The decoder's output frames: their addresses (a new one after the start means it reallocated: logged, the first 16).
    {
        bool known = false;
        for (int i = 0; i < s_gv.nAddrs && !known; i++)
            known = s_gv.addrs[i] == y;
        if (!known && s_gv.nAddrs < 16)
        {
            s_gv.addrs[s_gv.nAddrs++] = y;
            LogFmt(LOG_INFO, "Video: GNM: decoder frame #%d at %p (UV %p, pitch %d)", s_gv.nAddrs, (const void *)y, (const void *)uv, pitch);
        }
    }
    // Never the shown target (the next draws may still read it); with 3 that leaves the one shown before, a frame ago at least.
    // Neither the shown target nor the one before it (Piglet's queued frames may still sample both).
    int slot = 0;
    while (slot == s_gv.shown || slot == s_gv.prev)
        slot++;
    if (!GnmVideoConvert(slot, y, uv, pitch, w, h, bt709, fullRange))
    {
        s_videoWhy = "GNM conversion submit failed";
        return false;
    }
    s_gv.pending = slot;
    s_gv.next = (slot + 1) % 3;
    // Synchronous by default (avplayer_gnm_sync=0 overlaps): nothing of Piglet's runs while GNM draws, as in the tests that passed (~1 ms at 1080p).
    // (With avplayer_gnm_early=1 the frame goes back first and the draw waits for the conversion instead.)
    if (s_gv.sync && !s_gv.early && !GnmPromote(200000))
    {
        s_videoWhy = "the GNM conversion isn't done after 200 ms";
        GnmVideoLogLabels(s_videoWhy.c_str());
        return false;
    }
    return true;
}
#endif // HOST_SMOKE
} // namespace

void RenderSetGnmVideo(bool on)
{
    s_gnmVideo = on;
    s_gv.nAddrs = 0;
    s_gv.sync = DownloadOptionString("avplayer_gnm_sync") != "0";
    s_gv.early = DownloadOptionString("avplayer_gnm_early") == "1";
    if (!on)
        s_gv.pending = -1;
}
