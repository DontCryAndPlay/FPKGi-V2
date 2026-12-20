#pragma once
// Host stand-in for the few libkernel calls the UI-side sources use.
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
static inline int32_t sceKernelUsleep(uint32_t us) { return usleep(us); }
static inline int32_t sceKernelDebugOutText(int32_t, const char *text) { fputs(text, stderr); return 0; }
#include <fcntl.h>
// Crash handler file writes (FreeBSD flag values translated to the host's).
static inline int32_t sceKernelOpen(const char *path, int32_t flags, int mode)
{
    int f = ((flags & 3) == 1 ? O_WRONLY : (flags & 3) == 2 ? O_RDWR : O_RDONLY) | ((flags & 0x8) ? O_APPEND : 0) | ((flags & 0x200) ? O_CREAT : 0);
    return open(path, f, mode);
}
static inline size_t sceKernelWrite(int32_t fd, const void *data, size_t size) { return (size_t)write(fd, data, size); }
static inline int32_t sceKernelFsync(int32_t fd) { return fsync(fd); }
static inline int32_t sceKernelClose(int32_t fd) { return close(fd); }
#include <pthread.h>
static inline pthread_t scePthreadSelf() { return pthread_self(); }
static inline void scePthreadYield() { sched_yield(); }
extern "C" uint32_t sceKernelLoadStartModule(const char *, size_t, const void *, uint32_t, void *, void *);
extern "C" int32_t sceKernelDlsym(int32_t, const char *, void **);
#include <sys/types.h>
extern "C" size_t sceKernelGetDirectMemorySize();
extern "C" int32_t sceKernelAvailableDirectMemorySize(off_t, off_t, size_t, off_t *, size_t *);
extern "C" int32_t sceKernelAvailableFlexibleMemorySize(size_t *);
static inline int32_t scePthreadSetprio(pthread_t, int) { return 0; }
static inline int32_t scePthreadGetprio(pthread_t, int32_t *p) { *p = 700; return 0; }
