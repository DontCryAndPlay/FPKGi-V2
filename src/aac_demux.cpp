// MP4 AAC audio demuxer (see aac_demux.hpp). Copyright (C) 2026 FPKGi V2 contributors, GPL-2.0-or-later.
#include "aac_demux.hpp"

#include <stdlib.h>
#include <string.h>

namespace aacdemux
{

namespace
{

constexpr uint32_t Fourcc(char a, char b, char c, char d)
{
    return ((uint32_t)(uint8_t)a << 24) | ((uint32_t)(uint8_t)b << 16) | ((uint32_t)(uint8_t)c << 8) | (uint32_t)(uint8_t)d;
}

inline uint16_t Be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
inline uint32_t Be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
inline uint64_t Be64(const uint8_t *p) { return ((uint64_t)Be32(p) << 32) | Be32(p + 4); }

const uint64_t kUnknownEnd = ~(uint64_t)0;
const uint32_t kMaxEntries = 1u << 24;  // 16M samples/chunks/runs: bounds the tables a corrupt box can ask for
const uint32_t kBatch = 3840;           // table read size, a multiple of 4, 8 and 12
const uint32_t kMaxEsds = 512;

const uint32_t kSampleRates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
const uint8_t kChannelsByConfig[8] = {0, 1, 2, 3, 4, 5, 6, 8};

struct Box
{
    uint32_t type;
    uint64_t start;
    uint64_t data; // first payload byte
    uint64_t end;
};

// A box payload range, found while walking and loaded later.
struct Ref
{
    bool has = false;
    uint64_t data = 0, end = 0;
    uint64_t Len() const { return end - data; }
    void Set(const Box &b)
    {
        has = true;
        data = b.data;
        end = b.end;
    }
};

struct Io
{
    const Reader &r;
    explicit Io(const Reader &reader) : r(reader) {}

    bool Read(uint64_t off, void *dst, uint32_t len) const
    {
        if (len == 0)
            return true;
        if (r.size && (off > r.size || len > r.size - off))
            return false;
        return r.read(r.user, off, dst, len);
    }

    // Header of the box at off inside a parent ending at limit.
    Status ReadBox(uint64_t off, uint64_t limit, Box *b) const
    {
        if (limit < off || limit - off < 8)
            return kBadFormat;
        uint8_t h[16];
        uint32_t want = (limit - off >= 16) ? 16 : 8;
        if (!Read(off, h, want))
        {
            want = 8; // the last box of a file of unknown size can be shorter than 16 bytes
            if (!Read(off, h, 8))
                return kReadError;
        }
        uint64_t size = Be32(h);
        uint32_t hdr = 8;
        if (size == 1)
        {
            if (want < 16 && !Read(off + 8, h + 8, 8))
                return kReadError;
            size = Be64(h + 8);
            hdr = 16;
        }
        else if (size == 0)
        {
            if (limit == kUnknownEnd)
                return kBadFormat;
            size = limit - off; // extends to the end of the parent
        }
        if (size < hdr || size > limit - off)
            return kBadFormat;
        b->type = Be32(h + 4);
        b->start = off;
        b->data = off + hdr;
        b->end = off + size;
        return kOk;
    }

    // fn(const Box &child) -> Status; kOk continues, anything else stops the walk (kStop is "found, stop cleanly").
    template <class F> Status Each(uint64_t from, uint64_t to, F fn) const
    {
        for (uint64_t off = from; to == kUnknownEnd || to - off >= 8;)
        {
            Box c;
            Status s = ReadBox(off, to, &c);
            if (s != kOk)
            {
                // unknown size: a failed header read is the end of the file
                if (to == kUnknownEnd && s == kReadError)
                    return kOk;
                return s;
            }
            s = fn(c);
            if (s != kOk)
                return s;
            if (c.end <= off)
                return kBadFormat;
            off = c.end;
        }
        return kOk;
    }
    template <class F> Status Each(const Box &parent, F fn) const { return Each(parent.data, parent.end, fn); }
};

const Status kStop = (Status)100; // internal: leave a walk early without an error

// What the walk over a trak found: where its tables are, loaded only if it turns out to be the AAC track.
struct TrakScan
{
    uint32_t trackId = 0;
    bool sound = false;
    bool haveMp4a = false;
    bool haveAsc = false;
    uint32_t stsdChannels = 0;
    TrackInfo info;
    Ref mdhd, stts, ctts, stsc, stsz, stz2, stco, co64, elst;
    TrakScan() { memset(&info, 0, sizeof(info)); }
};

// MSB-first bit reader over the AudioSpecificConfig.
struct Bits
{
    const uint8_t *p;
    uint32_t bits, pos;
    Bits(const uint8_t *data, uint32_t len) : p(data), bits(len * 8), pos(0) {}
    uint32_t Get(uint32_t n)
    {
        uint32_t v = 0;
        for (uint32_t i = 0; i < n; i++, pos++)
            v = (v << 1) | (pos < bits ? (uint32_t)((p[pos >> 3] >> (7 - (pos & 7))) & 1) : 0u);
        return v;
    }
    bool Overrun() const { return pos > bits; }
};

int RateIndex(uint32_t rate)
{
    for (int i = 0; i < 13; i++)
        if (kSampleRates[i] == rate)
            return i;
    return 15;
}

bool ParseAsc(const uint8_t *asc, uint32_t len, TrackInfo *t)
{
    Bits b(asc, len);
    uint32_t aot = b.Get(5);
    if (aot == 31)
        aot = 32 + b.Get(6);
    uint32_t sfi = b.Get(4);
    uint32_t rate = sfi == 15 ? b.Get(24) : (sfi < 13 ? kSampleRates[sfi] : 0);
    uint32_t chan = b.Get(4);
    uint32_t outRate = rate;
    bool sbr = false;
    uint32_t coreAot = aot;
    if (aot == 5 || aot == 29)
    {
        sbr = true;
        uint32_t esfi = b.Get(4);
        outRate = esfi == 15 ? b.Get(24) : (esfi < 13 ? kSampleRates[esfi] : 0);
        coreAot = b.Get(5);
        if (coreAot == 31)
            coreAot = 32 + b.Get(6);
    }
    if (b.Overrun() || rate == 0 || aot == 0)
        return false;
    t->audioObjectType = (uint8_t)aot;
    t->sbrExplicit = sbr;
    t->sampleRate = rate;
    t->outSampleRate = outRate;
    t->sampleRateIndex = (uint8_t)(sfi < 13 ? sfi : RateIndex(rate));
    t->channelConfig = (uint8_t)(chan & 15);
    if (chan < 8 && chan != 0)
        t->channels = kChannelsByConfig[chan];
    t->adtsProfile = (uint8_t)(coreAot >= 1 && coreAot <= 4 ? coreAot - 1 : 0);
    t->adtsPossible = coreAot >= 1 && coreAot <= 4 && t->sampleRateIndex < 13 && chan >= 1 && chan <= 7;
    return true;
}

// MPEG-4 descriptor header: tag, then the length in 1-4 bytes of 7 bits (top bit = more follow).
bool ReadDesc(const uint8_t *&p, const uint8_t *end, uint8_t *tag, uint32_t *len)
{
    if (end - p < 2)
        return false;
    *tag = *p++;
    uint32_t l = 0;
    for (int i = 0; i < 4 && p < end; i++)
    {
        uint8_t c = *p++;
        l = (l << 7) | (c & 0x7F);
        if (!(c & 0x80))
        {
            *len = l > (uint32_t)(end - p) ? (uint32_t)(end - p) : l; // muxers with a wrong length exist: clamp
            return true;
        }
    }
    return false;
}

// esds payload (FullBox) -> ES_Descriptor 0x03 -> DecoderConfigDescriptor 0x04 -> DecoderSpecificInfo 0x05.
bool ParseEsds(const uint8_t *buf, uint32_t len, TrakScan *s)
{
    if (len < 6)
        return false;
    const uint8_t *p = buf + 4, *end = buf + len;
    uint8_t tag;
    uint32_t dl;
    if (!ReadDesc(p, end, &tag, &dl) || tag != 0x03)
        return false;
    const uint8_t *es = p, *esEnd = p + dl;
    if (esEnd - es < 3)
        return false;
    uint8_t flags = es[2];
    es += 3;
    if (flags & 0x80)
        es += 2;
    if (flags & 0x40 && es < esEnd)
        es += 1 + *es;
    if (flags & 0x20)
        es += 2;
    while (es < esEnd)
    {
        if (!ReadDesc(es, esEnd, &tag, &dl))
            return false;
        if (tag == 0x04 && dl >= 13)
        {
            uint8_t oti = es[0];
            if (oti != 0x40 && oti != 0x66 && oti != 0x67 && oti != 0x68) // MPEG-4 audio, MPEG-2 AAC Main/LC/SSR
                return false;
            s->info.maxBitrate = Be32(es + 5);
            s->info.avgBitrate = Be32(es + 9);
            const uint8_t *q = es + 13, *qEnd = es + dl;
            while (q < qEnd)
            {
                uint8_t t2;
                uint32_t l2;
                if (!ReadDesc(q, qEnd, &t2, &l2))
                    return false;
                if (t2 == 0x05 && l2 >= 2 && l2 <= kMaxAscSize)
                {
                    memcpy(s->info.asc, q, l2);
                    s->info.ascLen = (uint8_t)l2;
                    return ParseAsc(q, l2, &s->info);
                }
                q += l2;
            }
            return false;
        }
        es += dl;
    }
    return false;
}

Status ParseMp4a(const Io &io, const Box &e, TrakScan *s)
{
    uint8_t b[28];
    if (e.end - e.data < 28 || !io.Read(e.data, b, 28))
        return kBadFormat;
    uint32_t version = Be16(b + 8);
    s->stsdChannels = Be16(b + 16);
    uint64_t at = e.data + 28 + (version == 1 ? 16 : version == 2 ? 36 : 0);
    s->haveMp4a = true;
    auto onEsds = [&](const Box &c) -> Status {
        uint64_t len = c.end - c.data;
        if (len > kMaxEsds)
            len = kMaxEsds;
        uint8_t buf[kMaxEsds];
        if (!io.Read(c.data, buf, (uint32_t)len))
            return kReadError;
        if (ParseEsds(buf, (uint32_t)len, s))
            s->haveAsc = true;
        return s->haveAsc ? kStop : kOk;
    };
    Status st = io.Each(at, e.end, [&](const Box &c) -> Status {
        if (c.type == Fourcc('e', 's', 'd', 's'))
            return onEsds(c);
        if (c.type == Fourcc('w', 'a', 'v', 'e')) // QuickTime-style: esds one level down
            return io.Each(c, [&](const Box &w) -> Status { return w.type == Fourcc('e', 's', 'd', 's') ? onEsds(w) : kOk; });
        return kOk;
    });
    return st == kStop ? kOk : st;
}

Status ParseStsd(const Io &io, const Ref &r, TrakScan *s)
{
    uint8_t b[8];
    if (r.Len() < 8 || !io.Read(r.data, b, 8))
        return kBadFormat;
    uint32_t n = Be32(b + 4);
    Status st = io.Each(r.data + 8, r.end, [&](const Box &e) -> Status {
        if (n-- == 0)
            return kStop;
        if (e.type == Fourcc('m', 'p', '4', 'a'))
        {
            Status m = ParseMp4a(io, e, s);
            return m != kOk ? m : kStop;
        }
        return kOk;
    });
    return st == kStop ? kOk : st;
}

Status ScanTrak(const Io &io, const Box &trak, TrakScan *s)
{
    return io.Each(trak, [&](const Box &c) -> Status {
        switch (c.type)
        {
        case Fourcc('t', 'k', 'h', 'd'):
        {
            uint8_t b[24];
            uint32_t need = 4 + 8 + 4; // v0: version/flags, creation, modification, track id
            if (c.end - c.data >= 4)
            {
                if (!io.Read(c.data, b, 4))
                    return kReadError;
                if (b[0] == 1)
                    need = 4 + 16 + 4;
                if (c.end - c.data < need || !io.Read(c.data, b, need))
                    return kBadFormat;
                s->trackId = Be32(b + need - 4);
            }
            return kOk;
        }
        case Fourcc('e', 'd', 't', 's'):
            return io.Each(c, [&](const Box &e) -> Status {
                if (e.type == Fourcc('e', 'l', 's', 't'))
                    s->elst.Set(e);
                return kOk;
            });
        case Fourcc('m', 'd', 'i', 'a'):
            return io.Each(c, [&](const Box &m) -> Status {
                if (m.type == Fourcc('m', 'd', 'h', 'd'))
                    s->mdhd.Set(m);
                else if (m.type == Fourcc('h', 'd', 'l', 'r'))
                {
                    uint8_t b[12];
                    if (m.end - m.data < 12 || !io.Read(m.data, b, 12))
                        return kBadFormat;
                    s->sound = Be32(b + 8) == Fourcc('s', 'o', 'u', 'n');
                }
                else if (m.type == Fourcc('m', 'i', 'n', 'f'))
                    return io.Each(m, [&](const Box &f) -> Status {
                        if (f.type != Fourcc('s', 't', 'b', 'l'))
                            return kOk;
                        return io.Each(f, [&](const Box &t) -> Status {
                            switch (t.type)
                            {
                            case Fourcc('s', 't', 's', 'd'):
                            {
                                Ref r;
                                r.Set(t);
                                return s->sound ? ParseStsd(io, r, s) : kOk;
                            }
                            case Fourcc('s', 't', 't', 's'): s->stts.Set(t); break;
                            case Fourcc('c', 't', 't', 's'): s->ctts.Set(t); break;
                            case Fourcc('s', 't', 's', 'c'): s->stsc.Set(t); break;
                            case Fourcc('s', 't', 's', 'z'): s->stsz.Set(t); break;
                            case Fourcc('s', 't', 'z', '2'): s->stz2.Set(t); break;
                            case Fourcc('s', 't', 'c', 'o'): s->stco.Set(t); break;
                            case Fourcc('c', 'o', '6', '4'): s->co64.Set(t); break;
                            }
                            return kOk;
                        });
                    });
                return kOk;
            });
        }
        return kOk;
    });
}

// Count of a "version/flags, entry_count, entries..." table, checked against the box size.
Status TableCount(const Io &io, const Ref &r, uint32_t entSize, uint32_t *count)
{
    uint8_t b[8];
    if (r.Len() < 8 || !io.Read(r.data, b, 8))
        return kBadFormat;
    uint32_t n = Be32(b + 4);
    if (n > kMaxEntries || (uint64_t)n * entSize > r.Len() - 8)
        return kBadFormat;
    *count = n;
    return kOk;
}

// Entries in batches: fn(const uint8_t *entry) for each of count entries starting at payload offset 'skip'.
template <class F> Status ForEntries(const Io &io, const Ref &r, uint32_t skip, uint32_t entSize, uint32_t count, F fn)
{
    uint8_t buf[kBatch];
    uint32_t perBatch = kBatch / entSize;
    uint64_t at = r.data + skip;
    for (uint32_t done = 0; done < count;)
    {
        uint32_t n = count - done < perBatch ? count - done : perBatch;
        if (!io.Read(at, buf, n * entSize))
            return kReadError;
        for (uint32_t i = 0; i < n; i++)
            fn(buf + i * entSize);
        done += n;
        at += (uint64_t)n * entSize;
    }
    return kOk;
}

template <class T> bool Alloc(T **p, uint32_t n)
{
    *p = (T *)malloc(sizeof(T) * (n ? n : 1));
    return *p != nullptr;
}

template <class T> void Release(T **p)
{
    free(*p);
    *p = nullptr;
}

} // namespace

struct Loader
{
    // Loads the tables of the chosen track into d. movieTimescale from mvhd (0 when not seen).
    static Status Load(const Io &io, const TrakScan &s, uint32_t movieTimescale, Demuxer *d)
    {
        if (!s.mdhd.has || !s.stts.has || !s.stsc.has || !(s.stsz.has || s.stz2.has) || !(s.stco.has || s.co64.has))
            return kBadFormat;
        TrackInfo &t = d->m_info;
        t = s.info;
        t.trackId = s.trackId;
        if (t.channels == 0)
            t.channels = s.stsdChannels;

        uint8_t b[32];
        uint32_t len = s.mdhd.Len() < 32 ? (uint32_t)s.mdhd.Len() : 32;
        if (len < 20 || !io.Read(s.mdhd.data, b, len))
            return kBadFormat;
        if (b[0] == 1)
        {
            if (len < 32)
                return kBadFormat;
            t.timescale = Be32(b + 20);
        }
        else
            t.timescale = Be32(b + 12);
        if (t.timescale == 0)
            return kBadFormat;

        Status st;
        // stts
        if ((st = TableCount(io, s.stts, 8, &d->m_sttsCount)) != kOk || !Alloc(&d->m_stts, d->m_sttsCount))
            return st != kOk ? st : kNoMemory;
        {
            uint32_t i = 0;
            uint64_t total = 0, ticks = 0;
            st = ForEntries(io, s.stts, 8, 8, d->m_sttsCount, [&](const uint8_t *e) {
                d->m_stts[i].count = Be32(e);
                d->m_stts[i].delta = Be32(e + 4);
                total += d->m_stts[i].count;
                ticks += (uint64_t)d->m_stts[i].count * d->m_stts[i].delta;
                i++;
            });
            if (st != kOk)
                return st;
            if (total > kMaxEntries)
                return kUnsupported;
            t.durationTicks = ticks;
            t.samplesPerFrame = d->m_sttsCount ? d->m_stts[0].delta : 0;
        }
        // ctts (version 0 offsets are unsigned in the spec, but encoders write negatives in either; read as signed)
        if (s.ctts.has)
        {
            if ((st = TableCount(io, s.ctts, 8, &d->m_cttsCount)) != kOk || !Alloc(&d->m_ctts, d->m_cttsCount))
                return st != kOk ? st : kNoMemory;
            uint32_t i = 0;
            st = ForEntries(io, s.ctts, 8, 8, d->m_cttsCount, [&](const uint8_t *e) {
                d->m_ctts[i].count = Be32(e);
                d->m_ctts[i].offset = (int32_t)Be32(e + 4);
                i++;
            });
            if (st != kOk)
                return st;
        }
        // stsz / stz2
        if (s.stsz.has)
        {
            uint8_t h[12];
            if (s.stsz.Len() < 12 || !io.Read(s.stsz.data, h, 12))
                return kBadFormat;
            d->m_uniformSize = Be32(h + 4);
            d->m_count = Be32(h + 8);
            if (d->m_count > kMaxEntries)
                return kUnsupported;
            if (d->m_uniformSize == 0)
            {
                if ((uint64_t)d->m_count * 4 > s.stsz.Len() - 12)
                    return kBadFormat;
                if (!Alloc(&d->m_sizes, d->m_count))
                    return kNoMemory;
                uint32_t i = 0;
                // header is 12 bytes; ForEntries' skip is relative to the payload start
                st = ForEntries(io, s.stsz, 12, 4, d->m_count, [&](const uint8_t *e) { d->m_sizes[i++] = Be32(e); });
                if (st != kOk)
                    return st;
            }
        }
        else
        {
            uint8_t h[12];
            if (s.stz2.Len() < 12 || !io.Read(s.stz2.data, h, 12))
                return kBadFormat;
            uint32_t field = h[7];
            d->m_count = Be32(h + 8);
            if (d->m_count > kMaxEntries)
                return kUnsupported;
            if (field != 4 && field != 8 && field != 16)
                return kBadFormat;
            uint64_t bytes = ((uint64_t)d->m_count * field + 7) / 8;
            if (bytes > s.stz2.Len() - 12 || !Alloc(&d->m_sizes, d->m_count))
                return bytes > s.stz2.Len() - 12 ? kBadFormat : kNoMemory;
            uint32_t i = 0;
            if (field == 16)
                st = ForEntries(io, s.stz2, 12, 2, d->m_count, [&](const uint8_t *e) { d->m_sizes[i++] = Be16(e); });
            else if (field == 8)
                st = ForEntries(io, s.stz2, 12, 1, d->m_count, [&](const uint8_t *e) { d->m_sizes[i++] = e[0]; });
            else
            {
                // two samples per byte, high nibble first; an odd count leaves half a byte
                st = ForEntries(io, s.stz2, 12, 1, (uint32_t)bytes, [&](const uint8_t *e) {
                    if (i < d->m_count)
                        d->m_sizes[i++] = e[0] >> 4;
                    if (i < d->m_count)
                        d->m_sizes[i++] = e[0] & 15;
                });
            }
            if (st != kOk)
                return st;
        }
        if (d->m_sizes)
            for (uint32_t i = 0; i < d->m_count; i++)
                if (d->m_sizes[i] > t.maxFrameSize)
                    t.maxFrameSize = d->m_sizes[i];
        if (!d->m_sizes)
            t.maxFrameSize = d->m_uniformSize;
        t.sampleCount = d->m_count;
        t.frameCount = d->m_count;
        // stsc
        if ((st = TableCount(io, s.stsc, 12, &d->m_stscCount)) != kOk || !Alloc(&d->m_stsc, d->m_stscCount))
            return st != kOk ? st : kNoMemory;
        {
            uint32_t i = 0;
            st = ForEntries(io, s.stsc, 8, 12, d->m_stscCount, [&](const uint8_t *e) {
                d->m_stsc[i].firstChunk = Be32(e);
                d->m_stsc[i].samplesPerChunk = Be32(e + 4);
                d->m_stsc[i].firstSample = 0;
                i++;
            });
            if (st != kOk)
                return st;
        }
        // chunk offsets
        {
            bool wide = s.co64.has;
            const Ref &r = wide ? s.co64 : s.stco;
            if ((st = TableCount(io, r, wide ? 8 : 4, &d->m_chunkCount)) != kOk || !Alloc(&d->m_chunkOff, d->m_chunkCount))
                return st != kOk ? st : kNoMemory;
            uint32_t i = 0;
            if (wide)
                st = ForEntries(io, r, 8, 8, d->m_chunkCount, [&](const uint8_t *e) { d->m_chunkOff[i++] = Be64(e); });
            else
                st = ForEntries(io, r, 8, 4, d->m_chunkCount, [&](const uint8_t *e) { d->m_chunkOff[i++] = Be32(e); });
            if (st != kOk)
                return st;
        }
        if (d->m_count && (d->m_stscCount == 0 || d->m_chunkCount == 0 || d->m_stsc[0].firstChunk != 1))
            return kBadFormat;
        uint64_t first = 0;
        for (uint32_t i = 0; i < d->m_stscCount; i++)
        {
            if (d->m_stsc[i].samplesPerChunk == 0 || (i && d->m_stsc[i].firstChunk <= d->m_stsc[i - 1].firstChunk))
                return kBadFormat;
            if (i)
            {
                first += (uint64_t)(d->m_stsc[i].firstChunk - d->m_stsc[i - 1].firstChunk) * d->m_stsc[i - 1].samplesPerChunk;
                d->m_stsc[i].firstSample = first > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)first;
            }
        }

        // Edit list: the first non-empty edit starts the presentation at media_time; empty edits before it delay it.
        d->m_ptsShift = 0;
        if (s.elst.has && s.elst.Len() >= 8)
        {
            uint8_t h[8];
            if (!io.Read(s.elst.data, h, 8))
                return kReadError;
            uint32_t n = Be32(h + 4), ent = h[0] == 1 ? 20 : 12;
            uint64_t avail = (s.elst.Len() - 8) / ent;
            if (n > avail)
                n = (uint32_t)avail;
            if (n > 64)
                n = 64;
            uint64_t delayMovie = 0, firstDur = 0;
            int64_t mediaTime = 0;
            uint32_t edits = 0;
            st = ForEntries(io, s.elst, 8, ent, n, [&](const uint8_t *e) {
                uint64_t dur = h[0] == 1 ? Be64(e) : Be32(e);
                int64_t mt = h[0] == 1 ? (int64_t)Be64(e + 8) : (int64_t)(int32_t)Be32(e + 4);
                if (mt == -1 && edits == 0)
                    delayMovie += dur;
                else if (mt != -1 && edits++ == 0)
                {
                    mediaTime = mt;
                    firstDur = dur;
                }
            });
            if (st != kOk)
                return st;
            int64_t delay = movieTimescale ? (int64_t)(delayMovie * t.timescale / movieTimescale) : 0;
            d->m_ptsShift = delay - mediaTime;
            // A single edit that ends before the last frames starts hides them (what ffmpeg and players do): the frames starting at or
            // after its end are not handed out. The priming before its start is kept, the decoder needs it. Several edits or a
            // duration of 0 ("until the end") leave the track whole.
            if (edits == 1 && firstDur && movieTimescale)
                d->TrimToEdit(mediaTime + (int64_t)(firstDur * t.timescale / movieTimescale));
        }
        t.frameCount = d->m_count;
        t.durationMs = (uint32_t)d->TicksToMs((int64_t)t.durationTicks);
        return kOk;
    }
};

const char *StatusName(Status s)
{
    switch (s)
    {
    case kOk: return "ok";
    case kReadError: return "read error";
    case kBadFormat: return "bad format";
    case kNoAacTrack: return "no AAC track";
    case kUnsupported: return "unsupported";
    case kNoMemory: return "out of memory";
    }
    return "?";
}

bool MakeAdtsHeader(const TrackInfo &t, uint32_t payload, uint8_t out[kAdtsHeaderSize])
{
    uint32_t len = payload + kAdtsHeaderSize;
    if (!t.adtsPossible || len > 0x1FFF)
        return false;
    out[0] = 0xFF;
    out[1] = 0xF1; // sync, MPEG-4, layer 0, no CRC
    out[2] = (uint8_t)((t.adtsProfile << 6) | (t.sampleRateIndex << 2) | (t.channelConfig >> 2));
    out[3] = (uint8_t)(((t.channelConfig & 3) << 6) | (len >> 11));
    out[4] = (uint8_t)(len >> 3);
    out[5] = (uint8_t)(((len & 7) << 5) | 0x1F); // buffer fullness 0x7FF (VBR)
    out[6] = 0xFC;                               // one raw data block
    return true;
}

Demuxer::Demuxer() : m_open(false), m_ptsShift(0), m_count(0), m_sizes(nullptr), m_uniformSize(0), m_chunkOff(nullptr), m_chunkCount(0),
                     m_stsc(nullptr), m_stscCount(0), m_stts(nullptr), m_sttsCount(0), m_ctts(nullptr), m_cttsCount(0)
{
    memset(&m_reader, 0, sizeof(m_reader));
    memset(&m_info, 0, sizeof(m_info));
    memset(&m_cur, 0, sizeof(m_cur));
}

Demuxer::~Demuxer() { Close(); }

void Demuxer::Close()
{
    Release(&m_sizes);
    Release(&m_chunkOff);
    Release(&m_stsc);
    Release(&m_stts);
    Release(&m_ctts);
    m_count = m_chunkCount = m_stscCount = m_sttsCount = m_cttsCount = m_uniformSize = 0;
    m_open = false;
    m_ptsShift = 0;
    memset(&m_info, 0, sizeof(m_info));
    memset(&m_cur, 0, sizeof(m_cur));
}

Status Demuxer::Open(const Reader &reader)
{
    Close();
    if (!reader.read)
        return kBadFormat;
    m_reader = reader;
    Io io(m_reader);

    uint32_t movieTimescale = 0;
    bool haveMoov = false, fragmented = false, loaded = false;
    TrakScan scan;
    Status result = kOk;
    uint64_t top = reader.size ? reader.size : kUnknownEnd;

    Status st = io.Each(0, top, [&](const Box &box) -> Status {
        if (box.type != Fourcc('m', 'o', 'o', 'v'))
        {
            if (box.type == Fourcc('m', 'o', 'o', 'f'))
                fragmented = true;
            return kOk;
        }
        haveMoov = true;
        // mvhd is read first so the edit list can be converted whatever the order of the children
        Status s = io.Each(box, [&](const Box &c) -> Status {
            if (c.type == Fourcc('m', 'v', 'h', 'd'))
            {
                uint8_t b[24];
                uint32_t need = 4 + 8 + 4;
                if (c.end - c.data < 4 || !io.Read(c.data, b, 4))
                    return kBadFormat;
                if (b[0] == 1)
                    need = 4 + 16 + 4;
                if (c.end - c.data < need || !io.Read(c.data, b, need))
                    return kBadFormat;
                movieTimescale = Be32(b + need - 4);
            }
            else if (c.type == Fourcc('m', 'v', 'e', 'x'))
                fragmented = true;
            return kOk;
        });
        if (s != kOk)
            return s;
        return io.Each(box, [&](const Box &c) -> Status {
            if (c.type != Fourcc('t', 'r', 'a', 'k') || loaded)
                return kOk;
            scan = TrakScan();
            Status t = ScanTrak(io, c, &scan);
            if (t != kOk)
                return t;
            if (!scan.sound || !scan.haveMp4a || !scan.haveAsc)
                return kOk;
            t = Loader::Load(io, scan, movieTimescale, this);
            if (t != kOk)
                return t;
            loaded = true;
            return kStop; // the rest of the file is not needed
        });
    });
    result = st == kStop ? kOk : st;
    if (result == kOk && !haveMoov)
        result = kBadFormat;
    if (result == kOk && !loaded)
        result = fragmented ? kUnsupported : kNoAacTrack;
    if (result == kOk && m_count == 0 && fragmented)
        result = kUnsupported;
    if (result != kOk)
    {
        Close();
        return result;
    }
    m_open = true;
    Rewind();
    return kOk;
}

// Drops the frames whose media time is at or after endTicks from the end of the track (and from the duration).
void Demuxer::TrimToEdit(int64_t endTicks)
{
    uint64_t index = 0;
    int64_t dts = 0;
    for (uint32_t i = 0; i < m_sttsCount; i++)
    {
        int64_t run = (int64_t)m_stts[i].count * m_stts[i].delta;
        if (m_stts[i].delta && dts + run > endTicks)
        {
            // first frame of the run that starts at or after the end
            int64_t keep = (endTicks - dts + m_stts[i].delta - 1) / m_stts[i].delta;
            if (keep < 0)
                keep = 0;
            index += (uint64_t)keep;
            dts += keep * m_stts[i].delta;
            if (index < m_count)
            {
                m_count = (uint32_t)index;
                m_info.durationTicks = (uint64_t)dts;
            }
            return;
        }
        index += m_stts[i].count;
        dts += run;
    }
}

int64_t Demuxer::MsToTicks(int64_t ms) const
{
    int64_t v = ms * (int64_t)m_info.timescale;
    return v >= 0 ? (v + 500) / 1000 : -((-v + 500) / 1000);
}

int64_t Demuxer::TicksToMs(int64_t ticks) const
{
    if (m_info.timescale == 0)
        return 0;
    int64_t v = ticks * 1000, h = m_info.timescale / 2;
    return v >= 0 ? (v + h) / m_info.timescale : -((-v + h) / m_info.timescale);
}

void Demuxer::Rewind() { SeekFrame(0); }

bool Demuxer::SeekFrame(uint32_t idx)
{
    Cursor &c = m_cur;
    memset(&c, 0, sizeof(c));
    c.chunk = 0xFFFFFFFFu;
    c.sample = idx < m_count ? idx : m_count;
    if (idx >= m_count)
        return false;

    // time state: walk stts and ctts to the frame
    uint64_t acc = 0;
    int64_t dts = 0;
    bool found = false;
    c.sttsRun = 0;
    c.sttsLeft = 0;
    for (uint32_t i = 0; i < m_sttsCount && !found; i++)
    {
        c.sttsRun = i;
        if (idx - acc < m_stts[i].count)
        {
            c.sttsLeft = (uint32_t)(m_stts[i].count - (idx - acc));
            dts += (int64_t)(idx - acc) * m_stts[i].delta;
            found = true;
            break;
        }
        acc += m_stts[i].count;
        dts += (int64_t)m_stts[i].count * m_stts[i].delta;
        c.sttsLeft = 0;
    }
    if (!found && m_sttsCount) // stts shorter than the sample count: the last duration repeats
        dts += (int64_t)(idx - acc) * m_stts[m_sttsCount - 1].delta;
    c.dts = dts;
    acc = 0;
    c.cttsRun = 0;
    c.cttsLeft = 0;
    for (uint32_t i = 0; i < m_cttsCount; i++)
    {
        c.cttsRun = i;
        if (idx - acc < m_ctts[i].count)
        {
            c.cttsLeft = (uint32_t)(m_ctts[i].count - (idx - acc));
            break;
        }
        acc += m_ctts[i].count;
        c.cttsLeft = 0;
    }

    // position state: stsc run, chunk, offset inside the chunk
    uint32_t run = 0;
    while (run + 1 < m_stscCount && m_stsc[run + 1].firstSample <= idx)
        run++;
    uint32_t spc = m_stsc[run].samplesPerChunk, rel = idx - m_stsc[run].firstSample;
    uint32_t chunk = m_stsc[run].firstChunk - 1 + rel / spc, within = rel % spc;
    if (chunk >= m_chunkCount)
    {
        c.sample = m_count;
        return false;
    }
    uint64_t off = m_chunkOff[chunk];
    for (uint32_t k = idx - within; k < idx; k++)
        off += SampleSize(k);
    c.chunk = chunk;
    c.stscRun = run;
    c.left = spc - within;
    c.offset = off;
    return true;
}

bool Demuxer::Next(Frame *f)
{
    Cursor &c = m_cur;
    if (!m_open || c.sample >= m_count)
        return false;
    if (c.left == 0)
    {
        uint32_t ch = c.chunk + 1; // wraps from 0xFFFFFFFF to 0 for the first chunk
        if (ch >= m_chunkCount)
            return false;
        while (c.stscRun + 1 < m_stscCount && ch >= m_stsc[c.stscRun + 1].firstChunk - 1)
            c.stscRun++;
        c.chunk = ch;
        c.left = m_stsc[c.stscRun].samplesPerChunk;
        c.offset = m_chunkOff[ch];
    }
    uint32_t size = SampleSize(c.sample);
    if (m_reader.size && (c.offset > m_reader.size || size > m_reader.size - c.offset))
        return false;

    while (c.sttsLeft == 0 && c.sttsRun + 1 < m_sttsCount)
    {
        c.sttsRun++;
        c.sttsLeft = m_stts[c.sttsRun].count;
    }
    uint32_t delta = m_sttsCount ? m_stts[c.sttsRun].delta : 0; // past the end of stts: the last duration repeats
    while (c.cttsLeft == 0 && c.cttsRun + 1 < m_cttsCount)
    {
        c.cttsRun++;
        c.cttsLeft = m_ctts[c.cttsRun].count;
    }
    int32_t cts = (m_cttsCount && c.cttsLeft) ? m_ctts[c.cttsRun].offset : 0;

    f->offset = c.offset;
    f->size = size;
    f->index = c.sample;
    f->durationTicks = delta;
    f->dtsTicks = c.dts + m_ptsShift;
    f->ptsTicks = f->dtsTicks + cts;
    f->ptsMs = TicksToMs(f->ptsTicks);

    c.offset += size;
    c.left--;
    c.sample++;
    c.dts += delta;
    if (c.sttsLeft)
        c.sttsLeft--;
    if (c.cttsLeft)
        c.cttsLeft--;
    return true;
}

bool Demuxer::SeekMs(int64_t ms)
{
    if (!m_open)
        return false;
    int64_t media = MsToTicks(ms) - m_ptsShift;
    uint64_t idx = 0;
    if (media > 0)
    {
        int64_t dts = 0;
        bool found = false;
        for (uint32_t i = 0; i < m_sttsCount && !found; i++)
        {
            int64_t run = (int64_t)m_stts[i].count * m_stts[i].delta;
            if (media < dts + run && m_stts[i].delta)
            {
                idx += (uint64_t)((media - dts) / m_stts[i].delta);
                found = true;
            }
            else
            {
                idx += m_stts[i].count;
                dts += run;
            }
        }
    }
    return SeekFrame(idx > m_count ? m_count : (uint32_t)idx);
}

bool Demuxer::ReadFrame(const Frame &f, void *dst, uint32_t cap) const
{
    if (!m_open || f.size > cap)
        return false;
    if (f.size == 0)
        return true;
    return m_reader.read(m_reader.user, f.offset, dst, f.size);
}

bool Demuxer::ReadAdtsFrame(const Frame &f, uint8_t *dst, uint32_t cap, uint32_t *len) const
{
    if (!m_open || f.size > cap || cap - f.size < kAdtsHeaderSize || !MakeAdtsHeader(m_info, f.size, dst))
        return false;
    if (f.size && !m_reader.read(m_reader.user, f.offset, dst + kAdtsHeaderSize, f.size))
        return false;
    *len = f.size + kAdtsHeaderSize;
    return true;
}

} // namespace aacdemux
