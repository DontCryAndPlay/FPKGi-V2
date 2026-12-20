#pragma once

// libSceVideodec2 (the compute AVC decoder AvPlayer uses), called directly: our own declarations of its public structures (layouts observed
// on the console's firmware, sizes checked below) for vdec_bench.cpp and ownplayer.cpp. The entry points are resolved with sceKernelDlsym.
#include <stddef.h>
#include <stdint.h>

struct Vd2ComputeMemory
{
    size_t thisSize;
    size_t cpuGpuSize;
    void *cpuGpu;
};
struct Vd2ComputeConfig
{
    size_t thisSize;
    uint16_t pipe, queue;
    bool checkMemoryType;
    uint8_t r0;
    uint16_t r1;
};
struct Vd2DecoderConfig
{
    size_t thisSize;
    uint32_t resourceType; // 1 = compute
    uint32_t codecType;    // 1 = AVC
    uint32_t profile, maxLevel;
    int32_t maxWidth, maxHeight, maxDpbFrames; // -1 = from the stream
    uint32_t pipelineDepth;
    void *computeQueue;
    uint64_t cpuAffinity; // 0 = inherit
    int32_t cpuPriority;  // -1 = inherit
    bool optimizeProgressive, checkMemoryType;
    uint8_t r0, r1;
    void *extra;
};
struct Vd2DecoderMemory
{
    size_t thisSize;
    size_t cpuSize;
    void *cpu;
    size_t gpuSize;
    void *gpu;
    size_t cpuGpuSize;
    void *cpuGpu;
    size_t maxFrameBufferSize;
    uint32_t frameBufferAlignment, r0;
};
struct VdInput // the same for libSceVideodec
{
    size_t thisSize;
    void *au;
    size_t auSize;
    uint64_t pts, dts, attached;
};
struct Vd2Output
{
    size_t thisSize;
    bool isValid, isError;
    uint8_t pictureCount;
    uint32_t codecType, width, pitch, height;
    void *frameBuffer;
    size_t frameBufferSize;
};
struct Vd2FrameBuffer
{
    size_t thisSize;
    void *frameBuffer;
    size_t frameBufferSize;
    bool isAccepted;
};
static_assert(sizeof(Vd2DecoderConfig) == 72 && sizeof(Vd2DecoderMemory) == 72 && sizeof(VdInput) == 48 && sizeof(Vd2Output) == 48 &&
                  sizeof(Vd2FrameBuffer) == 32 && sizeof(Vd2ComputeConfig) == 16,
              "Videodec2 structure sizes");


// SceVideodec2AvcPictureInfo (sceVideodec2GetPictureInfo): the fields we read, at their offsets in the 104-byte structure.
enum
{
    VD2_PIC_SIZE = 104,
    VD2_PIC_VALID = 8,      // bool
    VD2_PIC_ATTACHED = 32,  // uint64_t: InputData.attachedData of the access unit
    VD2_PIC_IDR = 40,       // uint8_t
    VD2_PIC_CROP_LEFT = 56, // 4 x uint32_t: left, right, top, bottom (in the SPS's crop units)
    VD2_PIC_FULL_RANGE = 80, // uint8_t video_full_range_flag
};
