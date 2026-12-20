#pragma once

#include <stdint.h>

// Checked against the disassembly of Piglet's glTexImageResourceSCE (libScePigletv2VSH.sprx): it needs a 32-byte descriptor, reads width/height
// from dword2 [13:0] / [27:14], depth [12:0] and pitch [26:13] from dword4, last level from dword3 [19:16], pow2 pad from dword3 bit 25 and the
// address from dword0 << 8 (plus dword1 [7:0] as bits 47:40).
// The GPU's texture descriptor (GCN "T#", sce::Gnm::Texture: 8 dwords) as far as the video player needs it, for
// glTexImageResourceSCE (GL_SCE_texture_resource): a texture backed by memory the decoder wrote, with no copy. The bit positions are GCN's
// image resource constant (Sea Islands ISA); the code works from a descriptor Piglet itself made for a luminance texture
// (glMapTextureResourceSCE), checks it against these fields, and only changes the address, size, pitch and tiling.
//   dword0: base address bits 39:8
//   dword1: base address bits 47:40 [7:0], min lod [19:8], data format [25:20], number format [29:26]
//   dword2: width - 1 [13:0], height - 1 [27:14]
//   dword3: dst sel x/y/z/w [11:0], base level [15:12], last level [19:16], tiling index [24:20], pow2 pad [25], type [31:28] (9 = 2D)
//   dword4: depth [12:0], pitch - 1 [26:13]
enum
{
    GNM_FMT_8 = 1,
    GNM_FMT_8_8_8_8 = 10,
    GNM_NUM_UNORM = 0,
    GNM_TYPE_2D = 9,
    GNM_TILE_LINEAR_ALIGNED = 8, // kTileModeDisplay_LinearAligned
};

struct GnmTexInfo
{
    uint64_t addr;
    int width, height, pitch;
    int dataFormat, numFormat, type, tiling, baseLevel, lastLevel;
};

inline GnmTexInfo GnmDecode(const uint32_t d[8])
{
    GnmTexInfo t;
    t.addr = ((uint64_t)d[0] << 8) | ((uint64_t)(d[1] & 0xFF) << 40);
    t.width = (int)(d[2] & 0x3FFF) + 1;
    t.height = (int)((d[2] >> 14) & 0x3FFF) + 1;
    t.pitch = (int)((d[4] >> 13) & 0x3FFF) + 1;
    t.dataFormat = (int)((d[1] >> 20) & 0x3F);
    t.numFormat = (int)((d[1] >> 26) & 0xF);
    t.type = (int)((d[3] >> 28) & 0xF);
    t.tiling = (int)((d[3] >> 20) & 0x1F);
    t.baseLevel = (int)((d[3] >> 12) & 0xF);
    t.lastLevel = (int)((d[3] >> 16) & 0xF);
    return t;
}

// Makes d (a descriptor of a one-channel 8-bit 2D texture) describe linear memory at addr: width x height texels, rows pitch texels apart,
// one level. addr must be 256-byte aligned. The swizzle, format and everything else stay as they were.
inline void GnmPatchLinear(uint32_t d[8], uint64_t addr, int width, int height, int pitch)
{
    d[0] = (uint32_t)(addr >> 8);
    d[1] = (d[1] & ~0xFFu) | (uint32_t)((addr >> 40) & 0xFF);
    d[2] = (d[2] & ~0x0FFFFFFFu) | (uint32_t)(width - 1) | ((uint32_t)(height - 1) << 14);
    // One level (base and last level 0), no power-of-two padding (it would round the pitch up), linear aligned tiling.
    d[3] = (d[3] & ~((0x1Fu << 20) | (1u << 25) | (0xFFu << 12))) | ((uint32_t)GNM_TILE_LINEAR_ALIGNED << 20);
    d[4] = (d[4] & ~((0x1FFFu) | (0x3FFFu << 13))) | ((uint32_t)(pitch - 1) << 13);
}

// What the template of a 8-bit one-channel width x height texture must look like for the patch above to be trusted.
inline bool GnmLooksLike8BitTexture(const uint32_t d[8], int width, int height)
{
    GnmTexInfo t = GnmDecode(d);
    return t.width == width && t.height == height && t.type == GNM_TYPE_2D && t.dataFormat == GNM_FMT_8 && t.numFormat == GNM_NUM_UNORM;
}

// The same for a 32-bit RGBA (8_8_8_8 unorm) texture: the GNM test (gnm_video.cpp) wraps memory the GPU wrote as one.
inline bool GnmLooksLikeRgba8Texture(const uint32_t d[8], int width, int height)
{
    GnmTexInfo t = GnmDecode(d);
    return t.width == width && t.height == height && t.type == GNM_TYPE_2D && t.dataFormat == GNM_FMT_8_8_8_8 && t.numFormat == GNM_NUM_UNORM;
}
