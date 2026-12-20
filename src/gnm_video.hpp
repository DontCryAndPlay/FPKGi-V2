#pragma once

#include <SDL2/SDL.h>

// GNM test: can GnmDriver (libSceGnmDriver.sprx, loaded on demand) submit GPU work from this process while Piglet's GLES2 UI runs?
// download_options.txt gnm_test=N, off by default. Runs once on the UI thread right after the splash is up (Piglet's context is current);
// any failure is logged ("GNM test: ...") and the app carries on as before.
//   1  a command buffer writes a label and two 100 MHz GPU timestamps; the CPU waits for them (500 ms at most)
//   6  900 conversions of a 1080p frame (GnmVideoConvert) overlapped with Piglet showing the previous one; 7 the same, each one waited for
void GnmTestRun(SDL_Renderer *r);

// Trailer conversion (avplayer_zerocopy=2, the default with the GPU renderer): the decoder's NV12 frames (read in place) are converted to RGBA
// by a compute dispatch of ours (assets/gnm/nv12_cs.ll) on a compute queue of ours into a ring of GnmVideoSlots() targets that Piglet wraps
// as textures (render.cpp). UI thread only.
bool GnmVideoInit();          // driver, memory (3 targets of 1920x1088); false (logged) if anything is missing
int GnmVideoSlots();
int GnmVideoPitch(int w);     // row pitch of a target, in texels
uint8_t *GnmVideoTarget(int slot);
// Submits the conversion of a w x h frame (Y rows pitch bytes apart, UV at uv) into slot; false (logged) if it can't.
// bt709 / fullRange pick the matrix.
bool GnmVideoConvert(int slot, const uint8_t *y, const uint8_t *uv, int pitch, int w, int h, bool bt709 = true, bool fullRange = false);
// 1 when the slot's last conversion is done (gpuUs: its GPU time, latencyUs: submit to now), 0 while pending, -1 bad slot.
int GnmVideoDone(int slot, uint64_t *gpuUs = nullptr, uint64_t *latencyUs = nullptr);
void GnmVideoLogLabels(const char *why); // the trailer slots' labels (start/end GPU timestamps), logged
