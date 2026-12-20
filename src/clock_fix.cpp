// clock_gettime ids: the toolchain's headers (musl) use Linux values, but clock_gettime itself is
// libkernel's (FreeBSD values). CLOCK_MONOTONIC (1) became FreeBSD's CLOCK_VIRTUAL: user CPU time
// of the process. Every "monotonic" time stood still while waiting (SDL_Delay(100) measured 0 ms),
// in our code and in libcurl (Curl_now), whose wait/backoff logic then misbehaved per TLS record.
// The Makefile wraps clock_gettime so every caller gets the FreeBSD id it meant.
#include <time.h>

extern "C" {
int __real_clock_gettime(int clockId, struct timespec *ts);

static int FreeBsdClock(int linuxId)
{
    switch (linuxId)
    {
    case 0: return 0;  // REALTIME
    case 1: return 4;  // MONOTONIC
    case 2: return 15; // PROCESS_CPUTIME_ID
    case 3: return 14; // THREAD_CPUTIME_ID
    case 4: return 4;  // MONOTONIC_RAW
    case 5: return 10; // REALTIME_COARSE -> REALTIME_FAST
    case 6: return 12; // MONOTONIC_COARSE -> MONOTONIC_FAST
    case 7: return 5;  // BOOTTIME -> UPTIME
    default: return linuxId;
    }
}

int __wrap_clock_gettime(int clockId, struct timespec *ts)
{
    return __real_clock_gettime(FreeBsdClock(clockId), ts);
}

// For the start-up clock check: the raw libkernel call with a FreeBSD id.
int RawClockGettime(int freeBsdId, struct timespec *ts)
{
    return __real_clock_gettime(freeBsdId, ts);
}
}
