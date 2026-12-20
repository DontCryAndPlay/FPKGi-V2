#pragma once

#include <stddef.h>
#include <stdint.h>

// struct statfs as the PS4 (FreeBSD, amd64) kernel fills it through libkernel's _fstatfs. The
// toolchain's <bits/statfs.h> has f_fsid as one uint32_t (fsid_t is two), so everything after it,
// f_fstypename included, sits 4 bytes early there; the counters before it are right in both. The
// mount names are 88 bytes in FreeBSD 9 (472 bytes in all) and 1024 from FreeBSD 12: the buffer has
// the larger size, so either fits.
struct KernelStatfs
{
    uint32_t f_version;
    uint32_t f_type;
    uint64_t f_flags;
    uint64_t f_bsize;
    uint64_t f_iosize;
    uint64_t f_blocks;
    uint64_t f_bfree;
    int64_t f_bavail;
    uint64_t f_files;
    int64_t f_ffree;
    uint64_t f_syncwrites;
    uint64_t f_asyncwrites;
    uint64_t f_syncreads;
    uint64_t f_asyncreads;
    uint64_t f_spare[10];
    uint32_t f_namemax;
    uint32_t f_owner;
    int32_t f_fsid[2];
    char f_charspare[80];
    char f_fstypename[16];
    char f_mntfromname[1024];
    char f_mntonname[1024];
};
static_assert(offsetof(KernelStatfs, f_bsize) == 16, "statfs layout");
static_assert(offsetof(KernelStatfs, f_blocks) == 32, "statfs layout");
static_assert(offsetof(KernelStatfs, f_bavail) == 48, "statfs layout");
static_assert(offsetof(KernelStatfs, f_fstypename) == 280, "statfs layout");
static_assert(sizeof(KernelStatfs) == 2344, "statfs layout");
