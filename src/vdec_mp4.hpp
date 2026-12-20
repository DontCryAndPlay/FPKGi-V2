#pragma once

// The H.264 track of an MP4 for the decoder benchmark (vdec_bench.cpp): sample tables (stsz, stsc, stco/co64, stss) and the avcC, and a
// sample as an Annex-B access unit. Pure code over bytes in memory: tests/vdec_mp4_test.cpp.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <utility>
#include <vector>

namespace vdecmp4
{
// What a trailer's moov may ask for (it comes from the network): box nesting, entries per table (19 hours of 60 fps), video tracks kept,
// bytes of one sample.
const int kMaxDepth = 16;
const uint32_t kMaxEntries = 1u << 22;
const size_t kMaxTracks = 8;
// Table entries a whole moov may make Walk read (every trak's tables together, a fixed-size stsz counted by its samples): thousands of
// traks each with a 4M-sample stsz used to keep the player busy for minutes.
const uint64_t kMaxWalkEntries = 3ull * kMaxEntries;
const uint32_t kMaxSample = 64u << 20;

// ---- MP4: the first video track's samples within the bytes we have ----
inline uint32_t Be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

struct Track
{
    bool video = false;
    std::vector<uint8_t> sps, pps;
    int lengthSize = 4, profile = 0, level = 0;
    int width = 0, height = 0; // the avc1 sample entry's
    std::vector<uint32_t> sizes;
    std::vector<uint64_t> chunkOffsets;
    std::vector<uint32_t> stsc; // triples: first chunk, samples per chunk, description
    std::vector<uint32_t> sync; // 1-based
    uint32_t timescale = 0;     // mdhd
    std::vector<uint32_t> stts; // pairs: count, delta
    std::vector<uint32_t> ctts; // pairs: count, offset (signed in version 1, read as int32)
};

struct Sample
{
    uint64_t offset;
    uint32_t size;
    bool sync;
    int64_t ptsMs; // decode time (stts) + composition offset (ctts), shifted so the earliest is 0 (Samples)
};

// A "version/flags, entry count, entries" table in b..e: the count when it fits the box and kMaxEntries, else 0 (the table is ignored).
inline uint32_t TableCount(const uint8_t *b, const uint8_t *e, size_t entSize, size_t skip = 8)
{
    if (e - b < (ptrdiff_t)skip)
        return 0;
    uint32_t n = Be32(b + skip - 4);
    return n <= kMaxEntries && (uint64_t)n * entSize <= (uint64_t)(e - b) - skip ? n : 0;
}

// Takes n entries from the walk's budget: false (and the budget spent, so nothing more is read) when they don't fit.
inline bool TakeEntries(uint64_t &budget, uint64_t n)
{
    if (n > budget)
    {
        budget = 0;
        return false;
    }
    budget -= n;
    return true;
}

// Walks the boxes in [p, end): containers are entered (at most kMaxDepth deep), the sample-table boxes read into t; a finished video track
// goes to out. A table that doesn't fit its box or kMaxEntries is ignored, the tracks of out hold kMaxEntries samples together, and once
// budget table entries have been read (kMaxWalkEntries for a whole moov) no further table is.
inline void WalkBoxes(const uint8_t *p, const uint8_t *end, Track &t, std::vector<Track> &out, uint64_t &budget, int depth)
{
    if (depth > kMaxDepth)
        return;
    while (end - p >= 8)
    {
        uint64_t size = Be32(p);
        uint32_t type = Be32(p + 4);
        size_t head = 8;
        if (size == 1 && end - p >= 16)
            size = (uint64_t)Be32(p + 8) << 32 | Be32(p + 12), head = 16;
        else if (size == 0)
            size = (uint64_t)(end - p);
        if (size < head || size > (uint64_t)(end - p))
            return;
        const uint8_t *b = p + head, *e = p + size;
        switch (type)
        {
        case 0x6D6F6F76: // moov
        case 0x6D646961: // mdia
        case 0x6D696E66: // minf
        case 0x7374626C: // stbl
            WalkBoxes(b, e, t, out, budget, depth + 1);
            break;
        case 0x7472616B: // trak
        {
            Track nt;
            WalkBoxes(b, e, nt, out, budget, depth + 1);
            size_t held = nt.sizes.size();
            for (const Track &o : out)
                held += o.sizes.size();
            if (nt.video && !nt.sizes.empty() && out.size() < kMaxTracks && held <= kMaxEntries)
                out.push_back(std::move(nt));
            break;
        }
        case 0x68646C72: // hdlr: version/flags, pre_defined, handler type
            // Only the media handler says 'vide'; QuickTime-style files also have a data handler ('alis' / 'url ') in minf, which used to
            // turn the flag off again (God of War, The Forest: "no H.264 track").
            if (e - b >= 12 && Be32(b + 8) == 0x76696465) // 'vide'
                t.video = true;
            break;
        case 0x73747364: // stsd: version/flags, count, then the sample entry
            if (e - b >= 16 && Be32(b + 12) == 0x61766331) // 'avc1'
            {
                const uint8_t *entry = b + 8, *entryEnd = e;
                if (Be32(entry) < (size_t)(e - entry))
                    entryEnd = entry + Be32(entry);
                if (entryEnd - entry >= 36)
                    t.width = entry[32] << 8 | entry[33], t.height = entry[34] << 8 | entry[35];
                // avc1: 8-byte header + 78 bytes of visual sample entry, then its boxes (avcC)
                for (const uint8_t *q = entry + 8 + 78; entryEnd - q >= 8;)
                {
                    uint32_t bs = Be32(q);
                    if (bs < 8 || bs > (uint32_t)(entryEnd - q))
                        break;
                    if (Be32(q + 4) == 0x61766343 && bs >= 8 + 7) // 'avcC'
                    {
                        const uint8_t *c = q + 8, *ce = q + bs;
                        t.profile = c[1], t.level = c[3], t.lengthSize = (c[4] & 3) + 1;
                        int nSps = c[5] & 31;
                        const uint8_t *r = c + 6;
                        for (int i = 0; i < nSps && ce - r >= 2; i++)
                        {
                            int len = r[0] << 8 | r[1];
                            if (ce - r < 2 + len)
                                break;
                            if (t.sps.empty())
                                t.sps.assign(r + 2, r + 2 + len);
                            r += 2 + len;
                        }
                        int nPps = ce - r >= 1 ? r[0] : 0;
                        r++;
                        for (int i = 0; i < nPps && ce - r >= 2; i++)
                        {
                            int len = r[0] << 8 | r[1];
                            if (ce - r < 2 + len)
                                break;
                            if (t.pps.empty())
                                t.pps.assign(r + 2, r + 2 + len);
                            r += 2 + len;
                        }
                    }
                    q += bs;
                }
            }
            break;
        case 0x7374737A: // stsz: version/flags, sample size, count, sizes
            if (e - b >= 12 && t.sizes.empty())
            {
                uint32_t fixed = Be32(b + 4), n = fixed ? Be32(b + 8) : TableCount(b, e, 4, 12);
                if (n <= kMaxEntries && TakeEntries(budget, n))
                    for (uint32_t i = 0; i < n; i++)
                        t.sizes.push_back(fixed ? fixed : Be32(b + 12 + 4 * i));
            }
            break;
        case 0x73747363: // stsc
            for (uint32_t i = 0, n = TableCount(b, e, 12), ok = TakeEntries(budget, n); ok && i < n; i++)
                for (int k = 0; k < 3; k++)
                    t.stsc.push_back(Be32(b + 8 + 12 * i + 4 * k));
            break;
        case 0x7374636F: // stco
            for (uint32_t i = 0, n = TableCount(b, e, 4), ok = TakeEntries(budget, n); ok && i < n; i++)
                t.chunkOffsets.push_back(Be32(b + 8 + 4 * i));
            break;
        case 0x636F3634: // co64
            for (uint32_t i = 0, n = TableCount(b, e, 8), ok = TakeEntries(budget, n); ok && i < n; i++)
                t.chunkOffsets.push_back((uint64_t)Be32(b + 8 + 8 * i) << 32 | Be32(b + 12 + 8 * i));
            break;
        case 0x6D646864: // mdhd: version 0: creation, modification, timescale (4 bytes each); version 1: 8, 8, 4
            if (e - b >= 24)
                t.timescale = b[0] == 1 ? (e - b >= 24 ? Be32(b + 20) : 0) : Be32(b + 12);
            break;
        case 0x73747473: // stts
            for (uint32_t i = 0, n = TableCount(b, e, 8), ok = TakeEntries(budget, n); ok && i < n; i++)
                t.stts.push_back(Be32(b + 8 + 8 * i)), t.stts.push_back(Be32(b + 12 + 8 * i));
            break;
        case 0x63747473: // ctts
            for (uint32_t i = 0, n = TableCount(b, e, 8), ok = TakeEntries(budget, n); ok && i < n; i++)
                t.ctts.push_back(Be32(b + 8 + 8 * i)), t.ctts.push_back(Be32(b + 12 + 8 * i));
            break;
        case 0x73747373: // stss
            for (uint32_t i = 0, n = TableCount(b, e, 4), ok = TakeEntries(budget, n); ok && i < n; i++)
                t.sync.push_back(Be32(b + 8 + 4 * i));
            break;
        }
        p += size;
    }
}

inline void Walk(const uint8_t *p, const uint8_t *end, Track &t, std::vector<Track> &out)
{
    uint64_t budget = kMaxWalkEntries;
    WalkBoxes(p, end, t, out, budget, 0);
}

// The top-level moov box of a file of fileSize bytes: where it starts and its size. read(pos, dst, len) -> bool fetches bytes. False when
// there is none (or too many boxes before it), a box doesn't fit the file, or the moov is over maxMoov bytes.
template <class ReadFn>
inline bool FindMoov(uint64_t fileSize, uint64_t maxMoov, ReadFn read, uint64_t &at, uint64_t &moovSize)
{
    uint64_t pos = 0;
    for (int boxes = 0; boxes < 4096 && pos <= fileSize && fileSize - pos >= 8; boxes++)
    {
        uint8_t h[16];
        if (!read(pos, h, 8))
            return false;
        uint64_t size = Be32(h), head = 8;
        uint32_t type = Be32(h + 4);
        if (size == 1)
        {
            if (!read(pos + 8, h + 8, 8))
                return false;
            size = (uint64_t)Be32(h + 8) << 32 | Be32(h + 12), head = 16;
        }
        else if (size == 0)
            size = fileSize - pos;
        if (size < head || size > fileSize - pos) // never a step that wraps or leaves the file
            return false;
        if (type == 0x6D6F6F76) // moov
        {
            if (size > maxMoov)
                return false;
            at = pos, moovSize = size;
            return true;
        }
        pos += size;
    }
    return false;
}

inline std::vector<Sample> SamplesNoTime(const Track &t, uint64_t have)
{
    std::vector<Sample> out;
    size_t s = 0, sy = 0, r = 0;
    for (size_t c = 0; c < t.chunkOffsets.size() && s < t.sizes.size(); c++)
    {
        // samples per chunk: the last stsc run whose first chunk <= c + 1 (the runs are in order)
        while (r + 5 < t.stsc.size() && t.stsc[r + 3] <= c + 1)
            r += 3;
        uint32_t per = r + 2 < t.stsc.size() && t.stsc[r] <= c + 1 ? t.stsc[r + 1] : 0;
        uint64_t off = t.chunkOffsets[c];
        for (uint32_t k = 0; k < per && s < t.sizes.size(); k++, s++)
        {
            // a sample that doesn't lie inside the bytes we have (or is absurdly big) ends the list; no sum that could wrap
            if (off > have || t.sizes[s] > have - off || t.sizes[s] > kMaxSample)
                return out;
            while (sy < t.sync.size() && t.sync[sy] < s + 1)
                sy++;
            out.push_back({off, t.sizes[s], t.sync.empty() || (sy < t.sync.size() && t.sync[sy] == s + 1), 0});
            off += t.sizes[s];
        }
    }
    return out;
}

// The samples within the first `have` bytes of the file, with their presentation times.
inline std::vector<Sample> Samples(const Track &t, uint64_t have)
{
    std::vector<Sample> out = SamplesNoTime(t, have);
    uint64_t dts = 0;
    size_t sttsRun = 0, cttsRun = 0;
    uint32_t sttsLeft = t.stts.size() >= 2 ? t.stts[0] : 0, cttsLeft = t.ctts.size() >= 2 ? t.ctts[0] : 0;
    int64_t minPts = INT64_MAX;
    uint32_t scale = t.timescale ? t.timescale : 90000;
    for (Sample &s : out)
    {
        int32_t comp = 0;
        if (cttsRun + 1 < t.ctts.size())
        {
            comp = (int32_t)t.ctts[cttsRun + 1];
            if (--cttsLeft == 0 && (cttsRun += 2) + 1 < t.ctts.size())
                cttsLeft = t.ctts[cttsRun];
        }
        s.ptsMs = ((int64_t)dts + comp) * 1000 / scale;
        minPts = s.ptsMs < minPts ? s.ptsMs : minPts;
        if (sttsRun + 1 < t.stts.size())
        {
            dts += t.stts[sttsRun + 1];
            if (--sttsLeft == 0 && (sttsRun += 2) + 1 < t.stts.size())
                sttsLeft = t.stts[sttsRun];
        }
    }
    for (Sample &s : out)
        s.ptsMs -= minPts == INT64_MAX ? 0 : minPts;
    return out;
}

// One sample as an Annex-B access unit (start codes; SPS/PPS before a sync sample). Returns the size, 0 if it doesn't fit.
inline size_t AnnexB(const Track &t, const uint8_t *file, const Sample &s, uint8_t *dst, size_t cap)
{
    size_t n = 0;
    auto put = [&](const uint8_t *src, size_t len) {
        if (n + 4 + len > cap)
            return false;
        dst[n] = 0, dst[n + 1] = 0, dst[n + 2] = 0, dst[n + 3] = 1;
        memcpy(dst + n + 4, src, len);
        n += 4 + len;
        return true;
    };
    if (s.sync && (!put(t.sps.data(), t.sps.size()) || !put(t.pps.data(), t.pps.size())))
        return 0;
    const uint8_t *p = file + s.offset, *e = p + s.size;
    while (e - p >= t.lengthSize)
    {
        uint32_t len = 0;
        for (int i = 0; i < t.lengthSize; i++)
            len = len << 8 | p[i];
        p += t.lengthSize;
        if (len > (uint32_t)(e - p) || !put(p, len))
            return 0;
        p += len;
    }
    return n;
}

} // namespace vdecmp4
