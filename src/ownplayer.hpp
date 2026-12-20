#pragma once

#include <stdint.h>

// The trailer's video without AvPlayer (download_options.txt avplayer_own=1): our MP4 demux (vdec_mp4.hpp) and libSceVideodec2 called
// directly, behind the same calls video.cpp makes to AvPlayer (it plugs these in as its "av" functions), so the reader, the ring, the pacer
// and the GNM conversion stay as they are. AvPlayer gives ~40 fps of the 1080p60 trailers; Videodec2 alone decoded the same clip at ~187.
// Audio: the MP4's AAC track (aac_demux.hpp) decoded by libSceAudiodec (M4AAC, ADTS frames) on a thread of its own, handed out as
// 16-bit PCM packets with their pts (GetAudio); video.cpp plays them and paces the video by the audio it has played.
namespace OwnPlayer
{
// What AvPlayer gets in its init data and we use the same way: the file callbacks (stream mode; null readOffset = a path is given),
// the texture allocator (the output frames come from video.cpp's frames arena) and the event callback (0x02 ready, 0x03 playing, 0x01 stopped).
struct Io
{
    void *fileObject;
    int (*readOffset)(void *, uint8_t *, uint64_t, uint32_t);
    uint64_t (*size)(void *);
    void *memObject;
    void *(*allocTexture)(void *, uint32_t align, uint32_t size);
    void (*freeTexture)(void *, void *);
    void *eventObject;
    void (*event)(void *, int32_t id, int32_t source, void *data);
};

// A decoded frame: NV12, Y rows pitch bytes apart, height rows of Y before the UV plane; the visible picture is width - cropRight by
// height - cropBottom. Valid until the next GetVideo.
struct Frame
{
    void *data;
    uint64_t ptsMs;
    uint32_t width, height, pitch, cropRight, cropBottom;
    bool fullRange;
};

void *Create(const Io &io);                  // null if libSceVideodec2 can't be used
int AddSource(void *h, const char *path);    // demux + decoder; < 0 on failure (logged)
int Start(void *h);
int Stop(void *h);
int Pause(void *h);
int Resume(void *h);
int Close(void *h);                          // frees everything, h is gone
bool GetVideo(void *h, Frame &f);            // the next frame in display order; the previous one goes back to the decoder
bool IsActive(void *h);
uint64_t CurrentTime(void *h);               // pts of the last frame handed out, ms
int Jump(void *h, uint64_t ms);              // from the sync sample at or before ms
bool StreamInfo(void *h, uint32_t *width, uint32_t *height, uint64_t *durationMs);

// The next decoded audio packet: interleaved 16-bit PCM, valid until the next call. false when none is ready (or there is no audio).
struct Audio
{
    const int16_t *pcm;
    uint32_t frames, channels, sampleRate;
    uint64_t ptsMs;
};
bool GetAudio(void *h, Audio &a);
bool HasAudio(void *h);
} // namespace OwnPlayer
