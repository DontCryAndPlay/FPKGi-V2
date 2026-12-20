// Host test of the adaptive download tuner in src/download.cpp (UpdateHostProfile, profile file):
// new hosts start at 16 connections / 512 KB, every download after the first is a trial one step
// up, a kept trial goes on up, a reverted one caps the knob, and old profile files still load.
#include "../../src/download.cpp"

extern "C" int sceKernelInstallExceptionHandler(int, void (*)(int, void *)) { return 0; }
extern "C" int32_t sceKernelAvailableFlexibleMemorySize(size_t *s) { *s = 4096ULL << 20; return 0; }
extern "C" size_t sceKernelGetDirectMemorySize() { return 0; }
extern "C" int32_t sceKernelAvailableDirectMemorySize(off_t, off_t, size_t, off_t *, size_t *) { return 0; }
const char *GetFWVersion() { return "9.00"; }
void NetTraceSetCurrent(NetTrace *) {}
void NetTraceSetReadAhead(bool) {}
int NetTraceCurrentSocket() { return -1; }
unsigned long LibcHeapLockCount() { return 0; }
unsigned long LibcHeapLockContended() { return 0; }
unsigned long LibcHeapBatches() { return 0; }
unsigned long LibcHeapPoolWaits() { return 0; }
void AllocCountersRead(AllocCounters *c) { *c = AllocCounters(); }
std::string LibcTopAllocCallers(int) { return ""; }

static int s_failures = 0;
#define CHECK(cond)                                                                                \
    do                                                                                             \
    {                                                                                              \
        if (!(cond))                                                                               \
        {                                                                                          \
            printf("FAIL line %d: %s\n", __LINE__, #cond);                                         \
            s_failures++;                                                                          \
        }                                                                                          \
    } while (0)

// One 100 MB download at the given speed (KB/s).
static void Download(HostProfile &p, int64_t kbps, int stalls = 0, bool failed = false)
{
    int64_t bytes = 100LL * 1024 * 1024;
    UpdateHostProfile(p, bytes, bytes / kbps, stalls, failed);
}

static int Conn(const HostProfile &p) { return kConnSteps[p.connIdx]; }

static void WriteProfiles(const char *text)
{
    FILE *f = fopen(kProfilesFile, "w");
    fputs(text, f);
    fclose(f);
}

int main()
{
    mkdir("/user", 0777);
    mkdir("/user/data", 0777);
    mkdir("/user/data/FPKGi", 0777);
    remove(kProfilesFile);

    // New host: 16 connections, 512 KB, no trial on the first download.
    HostProfile p = LoadHostProfile("cdn.example");
    CHECK(Conn(p) == 16 && kRcvStepsKb[p.rcvIdx] == 512 && p.trial == 0);

    // First download: baseline, then a trial one step up.
    Download(p, 20000);
    CHECK(p.bestKbps >= 19000 && p.trial == 1 && Conn(p) == 20);
    // Trial kept: the very next download tries 24 (no settled download in between).
    Download(p, 25000);
    CHECK(p.trial == 1 && Conn(p) == 24);
    // Trial not better: back to 20 and capped there, no more trials, rcvbuf never touched.
    Download(p, 24000);
    CHECK(p.trial == 0 && Conn(p) == 20 && kConnSteps[p.capConnIdx] == 20 && p.rcvIdx == 0);
    Download(p, 30000);
    CHECK(p.trial == 0 && Conn(p) == 20 && p.rcvIdx == 0);

    // A trial that stalls is stepped back and capped, even if it was fast.
    HostProfile q;
    q.host = "stall.example";
    Download(q, 20000);
    CHECK(q.trial == 1 && Conn(q) == 20);
    Download(q, 40000, 2);
    CHECK(q.trial == 0 && Conn(q) == 16 && kConnSteps[q.capConnIdx] == 16);

    // A failed settled download leaves the profile alone (no trial scheduled, nothing lowered).
    HostProfile r;
    r.host = "flaky.example";
    Download(r, 20000, 0, true);
    CHECK(r.trial == 0 && Conn(r) == 16 && r.bestKbps == 0);

    // Manual connections: no trials at all.
    s_options.manualConnections = true;
    HostProfile m;
    m.host = "manual.example";
    Download(m, 20000);
    CHECK(m.trial == 0 && Conn(m) == 16);
    s_options.manualConnections = false;

    // Profile file round trip.
    remove(kProfilesFile);
    SaveHostProfile(p);
    SaveHostProfile(q);
    HostProfile p2 = LoadHostProfile("cdn.example");
    CHECK(Conn(p2) == 20 && kConnSteps[p2.capConnIdx] == 20 && p2.bestKbps == p.bestKbps && p2.trial == 0);
    HostProfile q2 = LoadHostProfile("stall.example");
    CHECK(Conn(q2) == 16 && kConnSteps[q2.capConnIdx] == 16);

    // Old files: 5 fields (no best/trial), an rcvbuf trial pending at 1 MB, a settled 2 MB, 8 connections.
    WriteProfiles("FPKGI-PROFILES 1\n"
                  "old5.example 8 0 16 512\n"
                  "rcvtrial.example 12 1024 16 4096 30000 2\n"
                  "rcvset.example 8 2048 24 4096 30000 0\n"
                  "conntrial.example 20 512 24 512 30000 1\n");
    HostProfile o = LoadHostProfile("old5.example");
    CHECK(Conn(o) == 8 && o.rcvIdx == 0 && o.trial == 0 && o.bestKbps == 0 && o.capConnIdx == kConnStepCount - 1);
    HostProfile t = LoadHostProfile("rcvtrial.example");
    CHECK(Conn(t) == 12 && t.rcvIdx == 0 && t.trial == 0 && t.bestKbps == 30000);
    Download(t, 30000); // settled at 512 KB: next is a connections trial
    CHECK(t.trial == 1 && Conn(t) == 16 && t.rcvIdx == 0);
    HostProfile s2 = LoadHostProfile("rcvset.example");
    CHECK(Conn(s2) == 8 && s2.rcvIdx == 0 && s2.trial == 0);
    HostProfile c = LoadHostProfile("conntrial.example");
    CHECK(Conn(c) == 20 && c.trial == 1);
    Download(c, 32000); // pending connections trial from the old file is judged, kept, and goes on up
    CHECK(c.trial == 1 && Conn(c) == 24);
    // A new host is unaffected by the old file.
    HostProfile n = LoadHostProfile("new.example");
    CHECK(Conn(n) == 16 && n.rcvIdx == 0);

    printf(s_failures ? "tuner test: %d failures\n" : "tuner test: ok\n", s_failures);
    return s_failures ? 1 : 0;
}
