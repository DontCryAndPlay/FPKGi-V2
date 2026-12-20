// Host test of the decoder benchmark's MP4 demux (src/vdec_mp4.hpp): an MP4 head given on the command line (skipped without one) is
// parsed, and its first samples written as an Annex-B H.264 stream (second argument) for ffmpeg to decode.
#include "../src/vdec_mp4.hpp"
#include "../src/video_size.hpp"
#include <stdio.h>
#include <time.h>
#include <algorithm>
#include <pthread.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace vdecmp4;

// Boxes for a synthetic moov.
static void Put32(std::vector<uint8_t> &v, uint32_t x)
{
    v.push_back(x >> 24), v.push_back(x >> 16), v.push_back(x >> 8), v.push_back(x);
}

static std::vector<uint8_t> Box(const char *type, const std::vector<uint8_t> &body)
{
    std::vector<uint8_t> b;
    Put32(b, (uint32_t)(8 + body.size()));
    b.insert(b.end(), type, type + 4);
    b.insert(b.end(), body.begin(), body.end());
    return b;
}

static std::vector<uint8_t> Cat(std::initializer_list<std::vector<uint8_t>> parts)
{
    std::vector<uint8_t> v;
    for (const auto &p : parts)
        v.insert(v.end(), p.begin(), p.end());
    return v;
}

static std::vector<uint8_t> Hdlr(const char *type)
{
    std::vector<uint8_t> b(8, 0);
    b.insert(b.end(), type, type + 4);
    b.resize(b.size() + 13, 0);
    return Box("hdlr", b);
}

// A QuickTime-style moov (God of War / The Forest / Cities: Skylines trailers): mdia/hdlr 'vide' and then minf/hdlr 'alis' (the data
// handler), which once cleared the video flag ("no H.264 track"); an audio trak after it. Must give one video track, 3 samples, 1 sync.
static int QuickTimeCase()
{
    std::vector<uint8_t> avcC = {1, 77, 0, 41, 0xFF, 0xE1, 0, 4, 0x67, 77, 0, 41, 1, 0, 2, 0x68, 0xEE};
    std::vector<uint8_t> entry(78, 0);
    entry[6 + 1] = 1;                       // data reference index
    entry[24] = 1280 >> 8, entry[25] = 1280 & 255; // width at entry+32 (8 bytes of header before this body)
    entry[26] = 720 >> 8, entry[27] = 720 & 255;
    std::vector<uint8_t> avc1 = Box("avc1", Cat({entry, Box("avcC", avcC)}));
    std::vector<uint8_t> stsdBody(4, 0);
    Put32(stsdBody, 1);
    std::vector<uint8_t> stsd = Box("stsd", Cat({stsdBody, avc1}));
    std::vector<uint8_t> b;
    b.assign(4, 0), Put32(b, 0), Put32(b, 3), Put32(b, 100), Put32(b, 50), Put32(b, 50);
    std::vector<uint8_t> stsz = Box("stsz", b);
    b.assign(4, 0), Put32(b, 1), Put32(b, 1), Put32(b, 3), Put32(b, 1);
    std::vector<uint8_t> stsc = Box("stsc", b);
    b.assign(4, 0), Put32(b, 1), Put32(b, 1000);
    std::vector<uint8_t> stco = Box("stco", b);
    b.assign(4, 0), Put32(b, 1), Put32(b, 1);
    std::vector<uint8_t> stss = Box("stss", b);
    b.assign(4, 0), Put32(b, 1), Put32(b, 3), Put32(b, 1000);
    std::vector<uint8_t> stts = Box("stts", b);
    b.assign(12, 0), Put32(b, 30000), Put32(b, 3000), Put32(b, 0); // version 0: 24 bytes
    std::vector<uint8_t> mdhd = Box("mdhd", b);
    std::vector<uint8_t> stbl = Box("stbl", Cat({stsd, stts, stss, stsc, stsz, stco}));
    std::vector<uint8_t> minf = Box("minf", Cat({Box("vmhd", std::vector<uint8_t>(12, 0)), Hdlr("alis"), stbl}));
    std::vector<uint8_t> mdia = Box("mdia", Cat({mdhd, Hdlr("vide"), minf}));
    std::vector<uint8_t> trak = Box("trak", Cat({Box("tkhd", std::vector<uint8_t>(84, 0)), mdia}));
    std::vector<uint8_t> atrak = Box("trak", Box("mdia", Cat({Hdlr("soun"), Box("minf", Hdlr("alis"))})));
    std::vector<uint8_t> moov = Box("moov", Cat({trak, atrak}));
    Track none;
    std::vector<Track> tracks;
    Walk(moov.data(), moov.data() + moov.size(), none, tracks);
    std::vector<Sample> s = tracks.size() == 1 ? Samples(tracks[0], 2000) : std::vector<Sample>();
    bool ok = tracks.size() == 1 && tracks[0].sps.size() == 4 && tracks[0].pps.size() == 2 && tracks[0].width == 1280 && tracks[0].height == 720 &&
              s.size() == 3 && s[0].sync && !s[1].sync && s[1].offset == 1100 && s[2].ptsMs == 66;
    printf("QuickTime-style moov: %zu video tracks, %zu samples: %s\n", tracks.size(), s.size(), ok ? "ok" : "FAIL");
    if (!ok && tracks.size() == 1 && s.size() == 3)
        printf("  sps %zu pps %zu %dx%d sync %d %d offset %llu pts %lld\n", tracks[0].sps.size(), tracks[0].pps.size(), tracks[0].width, tracks[0].height, s[0].sync, s[1].sync, (unsigned long long)s[1].offset, (long long)s[2].ptsMs);
    return ok ? 0 : 1;
}

// ---- hostile trailers: what a server on the path (or a catalog owner) can put in a moov ----

static std::vector<uint8_t> Table(const char *type, std::initializer_list<uint32_t> words)
{
    std::vector<uint8_t> b;
    for (uint32_t w : words)
        Put32(b, w);
    return Box(type, b);
}

// trak > mdia > hdlr vide, minf > stbl > the given boxes
static std::vector<uint8_t> VideoTrak(const std::vector<uint8_t> &stbl)
{
    return Box("trak", Box("mdia", Cat({Hdlr("vide"), Box("minf", Box("stbl", stbl))})));
}

static std::vector<Track> WalkAll(const std::vector<uint8_t> &file)
{
    Track none;
    std::vector<Track> tracks;
    Walk(file.data(), file.data() + file.size(), none, tracks);
    return tracks;
}

static bool NestedMoov()
{
    std::vector<uint8_t> box = Box("moov", std::vector<uint8_t>());
    for (int i = 0; i < 20000; i++)
        box = Box("moov", box); // 160 KB
    return WalkAll(box).empty();
}

static bool StszCount()
{
    // 60 bytes asking for 4G samples of one byte: a fixed size and a count, then a list count that its box can't hold
    std::vector<uint8_t> a = Table("stsz", {0, 1, 0xFFFFFFFFu});
    std::vector<uint8_t> b = Table("stsz", {0, 0, 0x7FFFFFFFu, 100});
    std::vector<uint8_t> c = Table("stsz", {0, 7, kMaxEntries + 1});
    for (const std::vector<uint8_t> &z : {a, b, c})
        if (!WalkAll(Box("moov", VideoTrak(z))).empty())
            return false;
    return true;
}

static bool TracksShareTheLimit()
{
    // the biggest fixed-size table a track may hold, repeated in one trak and in many: the tracks together stay within kMaxEntries
    std::vector<uint8_t> big = Table("stsz", {0, 1, kMaxEntries});
    std::vector<uint8_t> traks, twice = Cat({big, big, big});
    for (int i = 0; i < 12; i++)
    {
        std::vector<uint8_t> t = VideoTrak(twice);
        traks.insert(traks.end(), t.begin(), t.end());
    }
    std::vector<Track> tracks = WalkAll(Box("moov", traks));
    size_t held = 0;
    for (const Track &t : tracks)
        held += t.sizes.size();
    return !tracks.empty() && held <= kMaxEntries && tracks.size() <= kMaxTracks;
}

static bool ManyTraksAreBounded()
{
    // 5000 traks, each a 52-byte fixed-size stsz of 4M samples (took 32 s before the walk had one budget): done well within a second,
    // and no more entries read than kMaxWalkEntries
    std::vector<uint8_t> traks, t = VideoTrak(Table("stsz", {0, 1, kMaxEntries}));
    for (int i = 0; i < 5000; i++)
        traks.insert(traks.end(), t.begin(), t.end());
    std::vector<uint8_t> moov = Box("moov", traks);
    time_t t0 = time(nullptr);
    std::vector<Track> tracks = WalkAll(moov);
    uint64_t budget = kMaxWalkEntries;
    Track none;
    std::vector<Track> again;
    WalkBoxes(moov.data(), moov.data() + moov.size(), none, again, budget, 0);
    return time(nullptr) - t0 <= 2 && !tracks.empty() && budget == 0;
}

static bool Table32Limits()
{
    // a table whose count is over what its box holds is ignored, not read as far as the box goes
    std::vector<uint8_t> stco = Table("stco", {0, 5, 1000, 2000}), stts = Table("stts", {0, 3, 1, 1000});
    std::vector<uint8_t> ok = Table("stco", {0, 2, 1000, 2000}), stsz = Table("stsz", {0, 0, 1, 50});
    std::vector<Track> tracks = WalkAll(Box("moov", VideoTrak(Cat({stco, stts, stsz}))));
    if (tracks.size() != 1 || !tracks[0].chunkOffsets.empty() || !tracks[0].stts.empty() || tracks[0].sizes.size() != 1)
        return false;
    tracks = WalkAll(Box("moov", VideoTrak(Cat({ok, stsz}))));
    return tracks.size() == 1 && tracks[0].chunkOffsets.size() == 2 && tracks[0].chunkOffsets[1] == 2000;
}

static int OffsetCases()
{
    int fails = 0;
    auto check = [&](bool cond, const char *what) {
        if (!cond)
            printf("FAIL: %s\n", what), fails++;
    };
    Track t;
    t.sizes = {0x20, 0x10};
    t.stsc = {1, 2, 1};
    t.chunkOffsets = {0xFFFFFFFFFFFFFFF0ull}; // offset + size wraps to 16 and used to pass the "inside the file" test
    check(Samples(t, 1000).empty(), "a chunk offset near 2^64 gives no sample");
    t.chunkOffsets = {1000 - 0x30};
    check(Samples(t, 1000).size() == 2, "samples that end exactly at the end of the bytes");
    t.chunkOffsets = {1000 - 0x2F};
    check(Samples(t, 1000).size() == 1, "the sample that ends one byte past the bytes is left out");
    t.chunkOffsets = {1001};
    check(Samples(t, 1000).empty(), "a chunk after the end");
    t.sizes = {0xFFFFFFF0u};
    t.chunkOffsets = {0};
    check(Samples(t, 1ull << 40).empty(), "a 4 GB sample is refused whatever the file size");
    // the stsc runs are looked up in order, once: 3 chunks of 2 samples, then 1 sample from chunk 3
    t.sizes = {1, 1, 1, 1, 1};
    t.stsc = {1, 2, 1, 3, 1, 1};
    t.chunkOffsets = {10, 20, 30};
    std::vector<Sample> s = Samples(t, 1000);
    check(s.size() == 5 && s[2].offset == 20 && s[3].offset == 21 && s[4].offset == 30, "stsc runs");
    return fails;
}

// A file on the heap for FindMoov
struct Mem
{
    std::vector<uint8_t> bytes;
    bool operator()(uint64_t pos, void *dst, uint32_t len) const
    {
        if (pos > bytes.size() || len > bytes.size() - pos)
            return false;
        memcpy(dst, bytes.data() + pos, len);
        return true;
    }
};

static bool MoovLoop()
{
    // a 108-byte box, then one with a 64-bit size of 2^64 - 108: the next position wrapped back to 0, forever
    Mem m;
    m.bytes.assign(200, 0);
    m.bytes[3] = 108, memcpy(&m.bytes[4], "free", 4);
    m.bytes[108 + 3] = 1, memcpy(&m.bytes[108 + 4], "free", 4);
    for (int i = 0; i < 8; i++)
        m.bytes[108 + 8 + i] = (uint8_t)(((0ull - 108ull) >> (56 - 8 * i)) & 255);
    uint64_t at = 0, size = 0;
    return !FindMoov(m.bytes.size(), 64u << 20, m, at, size);
}

static bool MoovBoxes()
{
    uint64_t at = 0, size = 0;
    Mem m;
    m.bytes = Cat({Box("ftyp", std::vector<uint8_t>(8, 0)), Box("free", std::vector<uint8_t>(30, 0)), Box("moov", std::vector<uint8_t>(40, 0)),
                   Box("mdat", std::vector<uint8_t>(100, 0))});
    if (!FindMoov(m.bytes.size(), 1 << 20, m, at, size) || at != 16 + 38 || size != 48)
        return false;
    if (FindMoov(m.bytes.size(), 47, m, at, size)) // over the limit given
        return false;
    // a moov that says it goes to the end (size 0)
    m.bytes = Cat({Box("ftyp", std::vector<uint8_t>(8, 0)), std::vector<uint8_t>{0, 0, 0, 0, 'm', 'o', 'o', 'v', 1, 2, 3, 4}});
    if (!FindMoov(m.bytes.size(), 1 << 20, m, at, size) || at != 16 || size != 12)
        return false;
    // a moov with a 64-bit size
    m.bytes = Cat({std::vector<uint8_t>{0, 0, 0, 1, 'm', 'o', 'o', 'v', 0, 0, 0, 0, 0, 0, 0, 24}, std::vector<uint8_t>(8, 0)});
    if (!FindMoov(m.bytes.size(), 1 << 20, m, at, size) || at != 0 || size != 24)
        return false;
    // a box that goes past the end of the file, one that is shorter than its header, no moov at all
    m.bytes = Cat({Box("ftyp", std::vector<uint8_t>(8, 0)), std::vector<uint8_t>{0, 0, 1, 0, 'm', 'o', 'o', 'v', 0, 0, 0, 0}});
    if (FindMoov(m.bytes.size(), 1 << 20, m, at, size))
        return false;
    m.bytes = Cat({Box("ftyp", std::vector<uint8_t>(8, 0)), std::vector<uint8_t>{0, 0, 0, 4, 'm', 'o', 'o', 'v', 0, 0, 0, 0}});
    if (FindMoov(m.bytes.size(), 1 << 20, m, at, size))
        return false;
    m.bytes = Box("ftyp", std::vector<uint8_t>(8, 0));
    if (FindMoov(m.bytes.size(), 1 << 20, m, at, size))
        return false;
    // a file of eight-byte boxes is given up on, not read to the end
    m.bytes.clear();
    for (int i = 0; i < 100000; i++)
        m.bytes.insert(m.bytes.end(), {0, 0, 0, 8, 'f', 'r', 'e', 'e'});
    return !FindMoov(m.bytes.size(), 1 << 20, m, at, size);
}

static bool VideoSizes()
{
    const std::string h = "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-1048575/41234567\r\nContent-Length: 1048576\r\n\r\n";
    if (ContentRangeTotal(h, 5) != 41234567 || ContentRangeTotal("HTTP/1.1 200 OK\r\n\r\n", 5) != 5)
        return false;
    if (ContentRangeTotal("content-range: bytes 0-1/777\r\n", 5) != 777 || ContentRangeTotal("Content-Range: bytes 0-1/*\r\n", 5) != 0)
        return false;
    // a server that claims the moon: 5 GB, 2^64 and beyond, and a catalog that does
    if (ContentRangeTotal("Content-Range: bytes 0-1/5368709120\r\n", 5) != 0 || ContentRangeTotal("Content-Range: bytes 0-1/18446744073709551615\r\n", 5) != 0 ||
        ContentRangeTotal("Content-Range: bytes 0-1/99999999999999999999999\r\n", 5) != 0 || ContentRangeTotal("HTTP/1.1 200 OK\r\n\r\n", kMaxVideoBytes + 1) != 0)
        return false;
    return ContentRangeTotal("Content-Range: bytes 0-1/4294967296\r\n", 5) == kMaxVideoBytes && SaneVideoSize(123456789) == 123456789 &&
           SaneVideoSize(kMaxVideoBytes + 1) == 0 && SaneVideoSize(~0ull) == 0;
}

struct Job
{
    bool (*fn)();
    bool result;
};

// Runs fn in a child process, so a crash, a hang or an abort on bad_alloc is a FAIL line and not the end of the test run: 1 GB of address
// space, 8 seconds, and a thread with the player's 1 MB stack.
static bool Isolated(const char *what, bool (*fn)())
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0)
    {
        struct rlimit lim = {1ull << 30, 1ull << 30};
        setrlimit(RLIMIT_AS, &lim);
        alarm(8);
        Job job = {fn, false};
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 1 << 20);
        pthread_t th;
        void *(*run)(void *) = [](void *arg) -> void * {
            Job *j = (Job *)arg;
            j->result = j->fn();
            return nullptr;
        };
        if (pthread_create(&th, &attr, run, &job) != 0)
            _exit(2);
        pthread_join(th, nullptr);
        _exit(job.result ? 0 : 1);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    printf("%s: %s", what, ok ? "ok\n" : "FAIL");
    if (!ok)
        printf(WIFSIGNALED(status) ? " (signal %d)\n" : " (exit %d)\n", WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
    return ok;
}

static int HostileCases()
{
    int fails = 0;
    fails += !Isolated("20000 nested moov boxes", NestedMoov);
    fails += !Isolated("stsz asking for 4G samples", StszCount);
    fails += !Isolated("stsz tables repeated and in many tracks", TracksShareTheLimit);
    fails += !Isolated("5000 traks with 4M-sample tables", ManyTraksAreBounded);
    fails += !Isolated("tables bigger than their box", Table32Limits);
    fails += !Isolated("box sizes that wrap the walk to the start", MoovLoop);
    fails += !Isolated("top-level boxes", MoovBoxes);
    fails += !Isolated("trailer sizes", VideoSizes);
    int o = OffsetCases();
    printf("chunk offsets and sample sizes: %s\n", o ? "FAIL" : "ok");
    return fails + o;
}

int main(int argc, char **argv)
{
    if (QuickTimeCase() != 0 || HostileCases() != 0)
        return 1;
    if (argc < 3)
    {
        printf("vdec_mp4_test: no MP4 given, skipped\n");
        return 0;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 1;
    std::vector<uint8_t> file;
    uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
        file.insert(file.end(), buf, buf + n);
    fclose(f);
    Track none;
    std::vector<Track> tracks;
    Walk(file.data(), file.data() + file.size(), none, tracks);
    if (tracks.empty())
    {
        printf("FAIL: no video track\n");
        return 1;
    }
    const Track &t = tracks[0];
    std::vector<Sample> s = Samples(t, file.size());
    int syncs = 0;
    for (const Sample &x : s)
        syncs += x.sync;
    printf("profile %d level %d length %d sps %zu pps %zu, %zu of %zu samples, %d sync\n", t.profile, t.level, t.lengthSize, t.sps.size(),
           t.pps.size(), s.size(), t.sizes.size(), syncs);
    printf("timescale %u, pts of the first samples:", t.timescale);
    for (size_t i = 0; i < s.size() && i < 12; i++)
        printf(" %lld", (long long)s[i].ptsMs);
    printf("\n");
    // every pts once, 1000/60 ms apart, in display order
    std::vector<int64_t> p;
    for (const Sample &x : s)
        p.push_back(x.ptsMs);
    std::sort(p.begin(), p.end());
    int64_t step = p.size() > 2 ? p[p.size() / 2] - p[p.size() / 2 - 1] : 0; // one frame (17 ms at 60 fps, 33 at 30)
    for (size_t i = 1; i + 8 < p.size(); i++) // (the cut at the end of the bytes given can leave out a B-frame)
        if (p[i] - p[i - 1] < step - 2 || p[i] - p[i - 1] > step + 2)
        {
            printf("FAIL: pts step %lld at %zu\n", (long long)(p[i] - p[i - 1]), i);
            return 1;
        }
    FILE *o = fopen(argv[2], "wb");
    std::vector<uint8_t> au(4 << 20);
    uint64_t hash = 0xCBF29CE484222325ull; // what ownplayer.cpp logs for the first 300 access units
    for (size_t i = 0; i < s.size(); i++)
    {
        const Sample &x = s[i];
        size_t len = AnnexB(t, file.data(), x, au.data(), au.size());
        if (i < 300)
            for (size_t k = 0; k < len; k++)
                hash = (hash ^ au[k]) * 0x100000001B3ull;
        if (i == 299)
            printf("FNV-1a 64 of the first 300 access units: %016llX\n", (unsigned long long)hash);
        if (!len)
        {
            printf("FAIL: sample at %llu didn't convert\n", (unsigned long long)x.offset);
            return 1;
        }
        fwrite(au.data(), 1, len, o);
    }
    fclose(o);
    return s.size() > 30 && syncs > 0 && !t.sps.empty() ? 0 : 1;
}
