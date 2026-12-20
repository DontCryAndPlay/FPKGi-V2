#pragma once

#include <functional>
#include <pthread.h>
#include <stdint.h>
#include <string>

// Threads created with pthread_create (libkernel) and an explicit stack size: PS4's default
// pthread stack is small, and std::thread gives no control over it. Creation and start are logged.
struct ThreadHandle
{
    pthread_t id;
    bool valid = false;
};

// Detached thread. Returns false (and logs) if it couldn't be created.
// 4 MB: curl + PolarSSL handshakes, JSON parsing and stb_image overflowed 512 KB on console
// (SIGBUS in "UI: main loop" while the catalog loader fetched apps.json).
const size_t kThreadStackBytes = 4 * 1024 * 1024;

bool StartThread(const char *name, std::function<void()> fn, size_t stackBytes = kThreadStackBytes);
// Joinable thread; join it with JoinThread.
bool StartJoinableThread(ThreadHandle &handle, const char *name, std::function<void()> fn, size_t stackBytes = kThreadStackBytes);
void JoinThread(ThreadHandle &handle);

// Names the calling thread for CurrentThreadName (StartThread does it; main calls it itself).
void RegisterCurrentThread(const char *name);
// Main thread: records its CPU mask and priority (new threads get them) and logs them.
void CaptureMainScheduling();
void SetUiThreadPriority(int prio); // download_options.txt ui_prio
// Callers of malloc in "download connection" threads (1 in 1000 sampled), top n as ELF addresses.
std::string LibcTopAllocCallers(int n);
// Name of the calling thread ("unregistered ..." if it wasn't created here). Lock-free: usable from the
// crash handler.
const char *CurrentThreadName();
// Name of the thread with this libkernel id (scePthreadSelf value), "-" for 0. Lock-free.
const char *ThreadNameOf(uintptr_t id);

// libc_locks.cpp: current holder of the heap / open-file locks (0 = free) and heap locks taken so far.
uintptr_t LibcHeapLockOwner();
uintptr_t LibcFileLockOwner();
unsigned long LibcHeapLockCount();
unsigned long LibcHeapLockContended(); // times the heap lock was already taken by another thread

// Heap (libc_locks.cpp). Debug option (download_options.txt heap=system): switches new blocks to the
// system allocator; call once SDL's video, window and renderer exist. On failure nothing changes.
bool LibcHeapInit(char *report, size_t reportSize);
// Per-thread cache in front of musl (blocks <= 64 KB); call first thing in main.
bool TcacheInit();
unsigned long LibcHeapBatches();   // refills that went to musl
unsigned long LibcHeapPoolWaits(); // times a per-class pool lock was busy
bool TcacheClassesOk();
// Blocks above 64 KB from direct memory (WB_ONION) instead of musl (set after the start-up benchmark).
void LibcLargeBlocksFromDirectMemory(bool on);
// Direct / flexible memory left, for the log.
std::string LibcMemoryReport();
const int kAllocNameSlots = 33;   // per distinct thread name (ThreadNameByIndex), last = unknown
const int kAllocSizeBuckets = 9;  // <=16, 64, 256, 1K, 4K, 16K, 64K, 1M, larger
struct AllocCounters
{
    unsigned long byName[kAllocNameSlots];
    unsigned long bySize[kAllocSizeBuckets];
};
void AllocCountersRead(AllocCounters *out);
int CurrentThreadNameIndex();        // index of the calling thread's name, -1 if unregistered
const char *ThreadNameByIndex(int i); // "" if unused
