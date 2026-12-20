#pragma once

#include <stddef.h>
#include <sys/types.h>

struct MemBenchResult
{
    double bssRead, heapRead, directRead; // MB/s, 0 = not measured
};

// Logs write/read/memcpy (and AES-128-GCM) speeds of .bss, malloc, stack, anonymous mmap and
// direct memory buffers. Run once at start-up.
MemBenchResult RunMemoryBenchmark();

// Direct memory (WB_ONION, CPU read/write), 64 KB granularity. Null on failure.
void *DirectMemoryAlloc(size_t size, off_t *physOut);
void DirectMemoryFree(void *addr, size_t size, off_t phys);
