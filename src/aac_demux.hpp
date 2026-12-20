// Standalone MP4 (ISO BMFF) AAC audio demuxer for FPKGi V2: finds the first AAC track, exposes its AudioSpecificConfig and
// hands out the raw access units (file offset, size, pts) through an iterator, so a CPU AAC decoder can be fed without
// AvPlayer. The file is never loaded: every byte comes through Reader::read, and only the audio track's sample tables are kept
// in memory (about 12 bytes per frame). No exceptions, no allocation after Open().
//
// Copyright (C) 2026 FPKGi V2 contributors
//
// This program is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as
// published by the Free Software Foundation; either version 2 of the License, or (at your option) any later version. It is
// distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
// or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace aacdemux
{

// Reads exactly len bytes at offset into dst. false on any error or short read. May be called with small lengths (box headers,
// 8-16 bytes) at scattered offsets while opening, so give it a block cache when it is backed by the network.
typedef bool (*ReadFn)(void *user, uint64_t offset, void *dst, uint32_t len);

struct Reader
{
    ReadFn read;
    void *user;
    uint64_t size; // file size in bytes; 0 when unknown (then the end is found when a read fails)
};

enum Status
{
    kOk = 0,
    kReadError,   // the Reader failed
    kBadFormat,   // not an MP4, or a box/table is inconsistent
    kNoAacTrack,  // no mp4a audio track with an AudioSpecificConfig
    kUnsupported, // fragmented MP4 (moof), more than 16M frames
    kNoMemory,
};

const char *StatusName(Status s);

const uint32_t kAdtsHeaderSize = 7;
const uint32_t kMaxAscSize = 48;

struct TrackInfo
{
    uint32_t trackId;
    uint32_t timescale;        // mdhd ticks per second (usually the sample rate)
    uint64_t durationTicks;    // sum of the stts durations of the frames handed out
    uint32_t durationMs;
    uint32_t frameCount;       // access units handed out (the stsz count, minus those an edit list hides at the end)
    uint32_t sampleCount;      // stsz sample count
    uint32_t maxFrameSize;     // largest access unit in bytes
    uint32_t samplesPerFrame;  // PCM samples per channel in a frame (stts delta of the first frame; 1024 for AAC LC)
    uint32_t sampleRate;       // Hz, the core rate of the AudioSpecificConfig (the one an ADTS header carries)
    uint32_t outSampleRate;    // Hz after explicit SBR (AOT 5/29), otherwise equal to sampleRate
    uint32_t channels;         // from channelConfiguration; the stsd channel count when that is 0 (PCE)
    uint32_t avgBitrate;       // bits/s from the esds, 0 when missing
    uint32_t maxBitrate;
    uint8_t audioObjectType;   // of the ASC: 2 = AAC LC, 1 = Main, 5 = SBR, 29 = PS ...
    uint8_t sampleRateIndex;   // ADTS sampling_frequency_index, 15 when the rate is not in the table
    uint8_t channelConfig;     // ASC/ADTS channel_configuration (0 = defined by a PCE, 7 = 7.1)
    bool sbrExplicit;          // AOT 5 or 29 in the ASC
    bool adtsPossible;         // ADTS can describe it: core AOT 1-4, rate in the table, channel config 1-7
    uint8_t adtsProfile;       // ADTS profile field (core AOT - 1)
    uint8_t ascLen;
    uint8_t asc[kMaxAscSize];  // raw AudioSpecificConfig (what decoders ask for as "extradata")
};

struct Frame
{
    uint64_t offset;      // file offset of the access unit
    uint32_t size;        // bytes
    uint32_t index;       // 0-based frame number
    uint32_t durationTicks;
    int64_t dtsTicks;     // media timeline shifted by the edit list (the same timeline as ptsTicks)
    int64_t ptsTicks;     // dts + ctts. Can be negative: the encoder priming that an edit list (elst) skips
    int64_t ptsMs;        // ptsTicks in milliseconds, rounded
};

// ADTS header (7 bytes, no CRC, MPEG-4, protection_absent=1) for an access unit of payloadSize bytes. false when ADTS cannot
// describe the stream (info.adtsPossible) or the frame is larger than 8184 bytes.
bool MakeAdtsHeader(const TrackInfo &info, uint32_t payloadSize, uint8_t out[kAdtsHeaderSize]);

class Demuxer
{
public:
    Demuxer();
    ~Demuxer();

    // Finds moov (before or after mdat), picks the first mp4a audio track and loads its sample tables. The Reader (and its
    // user data) must stay valid while the Demuxer is used.
    Status Open(const Reader &reader);
    void Close();
    bool IsOpen() const { return m_open; }
    const TrackInfo &Info() const { return m_info; }

    // Iteration. Next() fills the next frame and returns false at the end (or when a frame lies outside the file).
    void Rewind();
    bool Next(Frame *f);
    uint32_t NextIndex() const { return m_cur.sample; }
    // Positions on the frame whose duration holds the presentation time (clamped to the first frame; negative or 0 = start).
    // false when the time is past the end (Next() then returns false). All AAC frames are sync points.
    bool SeekMs(int64_t ms);
    bool SeekFrame(uint32_t index);

    // The access unit's bytes. false when cap is too small or the read fails.
    bool ReadFrame(const Frame &f, void *dst, uint32_t cap) const;
    // ADTS header followed by the access unit; *len gets the total size.
    bool ReadAdtsFrame(const Frame &f, uint8_t *dst, uint32_t cap, uint32_t *len) const;

private:
    Demuxer(const Demuxer &);
    Demuxer &operator=(const Demuxer &);

    friend struct Loader;

    struct StscRun
    {
        uint32_t firstChunk; // 1-based
        uint32_t samplesPerChunk;
        uint32_t firstSample; // 0-based index of the run's first sample
    };
    struct SttsRun
    {
        uint32_t count;
        uint32_t delta;
    };
    struct CttsRun
    {
        uint32_t count;
        int32_t offset;
    };
    struct Cursor
    {
        uint32_t sample;   // next sample to hand out
        uint32_t chunk;    // chunk of the previous sample (0xFFFFFFFF before the first)
        uint32_t stscRun;
        uint32_t left;     // samples left in the current chunk
        uint64_t offset;   // file offset of the next sample
        uint32_t sttsRun, sttsLeft;
        uint32_t cttsRun, cttsLeft;
        int64_t dts;       // media ticks of the next sample, before the edit list shift
    };

    uint32_t SampleSize(uint32_t i) const { return m_sizes ? m_sizes[i] : m_uniformSize; }
    void TrimToEdit(int64_t endTicks);
    int64_t MsToTicks(int64_t ms) const;
    int64_t TicksToMs(int64_t ticks) const;

    Reader m_reader;
    bool m_open;
    TrackInfo m_info;
    int64_t m_ptsShift; // ticks added to a media time to get the presentation time (edit list)

    uint32_t m_count;       // samples
    uint32_t *m_sizes;      // null when every sample has m_uniformSize
    uint32_t m_uniformSize;
    uint64_t *m_chunkOff;
    uint32_t m_chunkCount;
    StscRun *m_stsc;
    uint32_t m_stscCount;
    SttsRun *m_stts;
    uint32_t m_sttsCount;
    CttsRun *m_ctts;
    uint32_t m_cttsCount;

    Cursor m_cur;
};

} // namespace aacdemux
