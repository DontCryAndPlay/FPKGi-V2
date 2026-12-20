// Host test of src/download.cpp against tests/dltest/server.py: pieces, ordered writer, and the
// head-of-line rescue (slow ranges split between connections). The file must arrive intact.
#include <atomic>
#include <stdio.h>
#include <string>
#include <sys/types.h>
#include "../../src/download.hpp"
#include "../../src/net_trace.hpp"
#include "../../src/threads.hpp"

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

int main(int argc, char **argv)
{
    RegisterCurrentThread("main");
    bool ok = BeginDownload(argv[1], argv[2]);
    printf("BeginDownload: %d\n", ok);
    return ok ? 0 : 1;
}
