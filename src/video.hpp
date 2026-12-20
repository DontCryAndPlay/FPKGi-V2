#pragma once

#include <stdint.h>
#include <string>

// Trailer player: the system's AvPlayer (hardware H.264 + AAC) reading the portal's MP4 through our own HTTP
// Range reads (its file-replacement callbacks: no HTTPS of its own), sound through sceAudioOut, frames (NV12)
// handed to the UI, which draws them with RenderVideoFrame/RenderVideoDraw. One player at a time; every call
// from the UI thread. On the host a stub plays colour bars.
enum VideoState
{
    VIDEO_IDLE,
    VIDEO_LOADING,
    VIDEO_PLAYING,
    VIDEO_PAUSED,
    VIDEO_ENDED,
    VIDEO_ERROR,
};

struct VideoFrame
{
    const uint8_t *y = nullptr, *uv = nullptr; // valid until the next VideoNewFrame / VideoClose
    int pitch = 0, alignedH = 0;               // Y plane layout; U/V start at y + pitch * alignedH
    int w = 0, h = 0;                          // visible size
    bool bt709 = true, fullRange = false;
    bool zeroCopy = false;                     // y / uv are the decoder's memory (write-combined): only the GPU may read them
};

struct SDL_Renderer;
// Before VideoOpen (UI thread): can the GPU read the decoder's frames in place? Builds a test frame in write-combined GPU memory, wraps it
// as textures with GL_SCE_texture_resource and converts it; true when the colours come out right. The frames memory then is WC_GARLIC and
// frames are never copied by the CPU.
bool VideoZeroCopyProbe(SDL_Renderer *r);
void VideoZeroCopyDisable(); // for the rest of the session (the probe says no from now on)

// Starts loading (background thread); size/duration from the catalog (0 = unknown: asked from the server).
bool VideoOpen(const std::string &url, uint64_t size, double durationSec, int width, int height); // width/height from the catalog (0 = unknown)
void VideoClose(); // stops everything and frees the memory (blocks until the threads ended)
bool VideoCloseStuck(); // a player didn't stop in 3 s (left behind): no new one this session
VideoState VideoGetState();
enum VideoFrameResult
{
    VF_NONE,   // no frame yet
    VF_REPEAT, // the one on the screen stays (none is due)
    VF_NEW,    // f is a new frame to convert and show (call VideoFrameDone after)
};
// The frame for the display time displayMs (wall-clock ms of the vblank it will appear on): by its pts against the media clock.
VideoFrameResult VideoFrameAt(int64_t displayMs, VideoFrame &f);
void VideoFrameDone();             // after converting/uploading it: its slot is free for the next copy
void VideoPacingStats(int *shown, int *repeats, int *drops); // new frames shown, vblanks that repeated, frames dropped: since the last call
void VideoTogglePause();
void VideoSeek(int deltaMs);
int64_t VideoPositionMs();
int64_t VideoDurationMs();
void VideoCounters(int *decoded, int *lateDropped); // frames the player has given so far, and the late ones skipped
int VideoLoadPercent(); // file mode, while the MP4 is being downloaded: 0..100, else -1
bool VideoBuffering(int *percent); // stream mode: a read is waiting for data (percent of the read-ahead window filled)
std::string VideoError(); // English, for the log and a detail line
