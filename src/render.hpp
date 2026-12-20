#pragma once

#include <string>
#include <SDL2/SDL.h>

// The drawing calls of the UI, with SDL's signatures. One UI code path, two backends:
// - CPU (default): straight to SDL's software renderer.
// - GPU: OpenGL ES 2 (Piglet on the console). Only the renderer passed to RenderUseGpu draws on the
//   GPU; any other renderer (e.g. a software renderer over a surface, used to compose a background)
//   stays on SDL. Textures created for the GPU renderer are GL textures behind an SDL_Texture
//   pointer: every texture call has to go through these functions (they tell the two kinds apart).
//
// GPU details: small textures (glyphs, spinner frames, shape masks) share atlas pages; quads are
// batched (texture * vertex colour, one draw per run of the same texture and blend mode); render
// targets are not supported (RCreateTexture with SDL_TEXTUREACCESS_TARGET returns nullptr, and
// the UI then draws everything every frame).
SDL_Texture *RCreateTextureFromSurface(SDL_Renderer *r, SDL_Surface *s);
SDL_Texture *RCreateTexture(SDL_Renderer *r, Uint32 format, int access, int w, int h);
int RUpdateTexture(SDL_Texture *t, const SDL_Rect *rect, const void *pixels, int pitch);
void RDestroyTexture(SDL_Texture *t);
int RSetTextureBlendMode(SDL_Texture *t, SDL_BlendMode mode);
int RSetTextureColorMod(SDL_Texture *t, Uint8 r, Uint8 g, Uint8 b);
int RSetTextureAlphaMod(SDL_Texture *t, Uint8 a);
int RQueryTexture(SDL_Texture *t, Uint32 *format, int *access, int *w, int *h);
int RRenderCopy(SDL_Renderer *r, SDL_Texture *t, const SDL_Rect *src, const SDL_Rect *dst);
int RSetRenderTarget(SDL_Renderer *r, SDL_Texture *t);
int RSetRenderDrawBlendMode(SDL_Renderer *r, SDL_BlendMode mode);
int RSetRenderDrawColor(SDL_Renderer *r, Uint8 cr, Uint8 cg, Uint8 cb, Uint8 ca);
int RRenderFillRect(SDL_Renderer *r, const SDL_Rect *rect);
int RRenderClear(SDL_Renderer *r);

// GPU backend set-up, with a current GL context and `gl` (gl_api.hpp) filled in.
// RenderGlInit builds the shader programs (precompiled binaries on the console, their embedded
// GLSL source on the host) and the white texel; false + *error on failure.
bool RenderGlInit(int width, int height, std::string *error);
// Proof of concept frame: clear + one textured quad, read back; logs what it sees. false + *error
// if a GL call failed (the caller swaps).
bool RenderGlTestFrame(std::string *error);
// From now on `r` draws on the GPU.
void RenderUseGpu(SDL_Renderer *r);
bool RenderGpuActive();
// End of a GPU frame: draws what is batched. The caller swaps (or reads back), then calls
// RenderGlBeginFrame.
void RenderGlEndFrame();
void RenderGlBeginFrame();
// M1 path (UI drawn on the CPU): uploads an XBGR8888 surface into a screen-sized texture and draws
// it full screen.
bool RenderGlBlitSurface(SDL_Surface *s);
// Statistics line (draw calls, quads, uploads per frame), every 10 s from the present.
void RenderGlLogStats(double swapMs);

// Trailer frames (NV12: Y plane of pitch x alignedH, then interleaved U/V at half size). RenderVideoFrame takes a new
// frame: on the GPU renderer it is uploaded as two luminance textures and converted by blending passes into render
// targets (yuv.hpp, no shader of its own); on the CPU renderer, or when render targets are missing, it is converted
// on the CPU into an RGBA texture. RenderVideoDraw draws the last frame into dst (aspect is the caller's).
bool RenderVideoFrame(SDL_Renderer *r, const uint8_t *y, const uint8_t *uv, int pitch, int alignedH, int w, int h, bool bt709,
                      bool fullRange, bool zeroCopy = false);
void RenderVideoDraw(SDL_Renderer *r, const SDL_Rect &dst);
void RenderVideoRelease();
// A zero-copy frame (VideoFrame::zeroCopy) belongs to the GPU from RenderVideoFrame until this says no: the plane copies are behind a fence (never
// glFinish), polled with timeout 0. Call it once a frame, and again while waiting for the vblank (gpu.hpp GpuSetWaitHook); then VideoFrameDone.
bool RenderVideoFrameBusy();
// Before the decoder's memory goes away (VideoClose): waits up to timeoutMs for the GPU to be done with the frame it holds.
void RenderVideoFrameWait(int timeoutMs);
// True once the GPU held a decoder frame too long (twice > 150 ms, or once > 500 ms), or its fence failed: the player must be reopened without
// zero-copy.
bool RenderZeroCopyTripped();
bool RenderVideoMarkerCleanup(); // removes a stale marker; true if a zero-copy run left it
// eglGetProcAddress of the GPU session (null on the host): GL_SCE_* functions are only found through it, once a context is current.
void RenderSetProcResolver(void *(*fn)(const char *));
// The module's own EGL scene sync (eglPigletCreateSyncSCE / eglPigletClientWaitSyncSCE / eglPigletDestroySyncSCE) for the zero-copy decoder
// frames, where glFenceSync is a stub; null pointers where missing.
void RenderSetEglSync(void *display, void *create, void *wait, void *destroy);
void RenderTextureReport(const char *why); // logs the GPU texture memory by kind and the biggest textures (GPU renderer only)
std::string RenderVideoPath(); // "GPU passes" / "CPU (why)"
// Host test (GPU backend): a pattern through the GPU conversion vs the reference formula: worst channel error,
// -1 when the GPU path isn't available.
int RenderVideoSelfTest(SDL_Renderer *r);
// The same with the planes in memory the caller made (pitch x 32 and pitch x 16 bytes, writable, GPU-visible) read by the GPU through
// GL_SCE_texture_resource textures; -1 when that can't be set up.
int RenderVideoSelfTestZeroCopy(SDL_Renderer *r, uint8_t *yMem, uint8_t *uvMem, int pitch);

// GNM test (gnm_video.cpp): wraps w x h linear RGBA8 texels at mem (GPU-visible direct memory) as a texture (GL_SCE_texture_resource, a
// descriptor patched from Piglet's own), draws it 1:1 and compares the read-back with the memory: worst channel error, -1 when it can't be set up.
// With show, the frame is then cleared and the texture drawn into that rect, for the caller to present; RenderGnmTextureDrop deletes it.
int RenderGnmTextureCheck(SDL_Renderer *r, const void *mem, int w, int h, const SDL_Rect *show);
void RenderGnmTextureDrop();
// avplayer_zerocopy=2: zero-copy frames are converted by GnmDriver (gnm_video.hpp) instead of Piglet's plane copies (video.cpp sets it after
// GnmVideoInit; RenderVideoFrameBusy then means "the GNM conversion hasn't finished").
void RenderSetGnmVideo(bool on);
bool RenderGnmShow(SDL_Renderer *r, const void *mem, int w, int h, int pitch, const SDL_Rect &dst); // GNM stress test: draw only
