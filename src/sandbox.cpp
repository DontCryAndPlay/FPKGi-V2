// Leaving the app sandbox (see sandbox.hpp). One small function runs in kernel mode through the HEN's kexec
// system call and reads or writes this process's credentials directly; nothing else of the kernel is touched.
#include "sandbox.hpp"

#include <stddef.h>
#include <string.h>

namespace
{
// FreeBSD 9 / PS4 kernel layouts (thread, proc, ucred, filedesc).
const size_t kTdProc = 0x08;      // struct thread: td_proc
const size_t kProcNext = 0x00;    // struct proc: p_list.le_next (allproc, newest first)
const size_t kProcUcred = 0x40;   // p_ucred
const size_t kProcFd = 0x48;      // p_fd
const size_t kProcPid = 0xB0;     // p_pid
const size_t kCrUid = 0x04, kCrRuid = 0x08, kCrSvuid = 0x0C, kCrRgid = 0x14, kCrSvgid = 0x18;
const size_t kCrPrison = 0x30;
const size_t kCrAuthId = 0x58, kCrCaps0 = 0x60, kCrCaps1 = 0x68; // Sony's additions
const size_t kFdCdir = 0x10, kFdRdir = 0x18, kFdJdir = 0x20;

enum
{
    OP_GET,
    OP_SET,
    OP_FIND_ROOT, // init's prison and root vnode into cred.prison / cred.rdir
};

struct KernelRequest
{
    int op;
    int result; // 0 ok, -1 failed
    SandboxCred cred;
};

// Kernel-mode accessors: plain loads and stores (no library calls may run in kernel mode).
template <class T> inline __attribute__((always_inline)) T Load(uintptr_t base, size_t off)
{
    return *(volatile T *)(base + off);
}
template <class T> inline __attribute__((always_inline)) void Store(uintptr_t base, size_t off, T value)
{
    *(volatile T *)(base + off) = value;
}

// Runs in kernel mode: kexec calls it as fn(td, uap) with uap = {fn, arg} (the system call's arguments).
__attribute__((noinline)) int KernelCredOp(void *td, uintptr_t *uap)
{
    KernelRequest *rq = (KernelRequest *)uap[1];
    uintptr_t proc = Load<uintptr_t>((uintptr_t)td, kTdProc);
    rq->result = -1;
    if (!proc)
        return 0;
    if (rq->op == OP_FIND_ROOT)
    {
        // Follow allproc towards older processes until init.
        for (int i = 0; i < 100000 && proc; i++)
        {
            if (Load<int32_t>(proc, kProcPid) == 1)
            {
                uintptr_t cr = Load<uintptr_t>(proc, kProcUcred), fd = Load<uintptr_t>(proc, kProcFd);
                if (!cr || !fd)
                    return 0;
                rq->cred.prison = Load<uint64_t>(cr, kCrPrison);
                rq->cred.rdir = Load<uint64_t>(fd, kFdRdir);
                rq->result = rq->cred.prison && rq->cred.rdir ? 0 : -1;
                return 0;
            }
            proc = Load<uintptr_t>(proc, kProcNext);
        }
        return 0;
    }
    uintptr_t cr = Load<uintptr_t>(proc, kProcUcred), fd = Load<uintptr_t>(proc, kProcFd);
    if (!cr || !fd)
        return 0;
    SandboxCred &c = rq->cred;
    if (rq->op == OP_GET)
    {
        c.uid = Load<uint32_t>(cr, kCrUid);
        c.ruid = Load<uint32_t>(cr, kCrRuid);
        c.svuid = Load<uint32_t>(cr, kCrSvuid);
        c.rgid = Load<uint32_t>(cr, kCrRgid);
        c.svgid = Load<uint32_t>(cr, kCrSvgid);
        c.prison = Load<uint64_t>(cr, kCrPrison);
        c.authId = Load<uint64_t>(cr, kCrAuthId);
        c.caps0 = Load<uint64_t>(cr, kCrCaps0);
        c.caps1 = Load<uint64_t>(cr, kCrCaps1);
        c.cdir = Load<uint64_t>(fd, kFdCdir);
        c.rdir = Load<uint64_t>(fd, kFdRdir);
        c.jdir = Load<uint64_t>(fd, kFdJdir);
    }
    else if (rq->op == OP_SET)
    {
        if (!c.prison || !c.cdir || !c.rdir || !c.jdir)
            return 0;
        Store<uint32_t>(cr, kCrUid, c.uid);
        Store<uint32_t>(cr, kCrRuid, c.ruid);
        Store<uint32_t>(cr, kCrSvuid, c.svuid);
        Store<uint32_t>(cr, kCrRgid, c.rgid);
        Store<uint32_t>(cr, kCrSvgid, c.svgid);
        Store<uint64_t>(cr, kCrPrison, c.prison);
        Store<uint64_t>(cr, kCrAuthId, c.authId);
        Store<uint64_t>(cr, kCrCaps0, c.caps0);
        Store<uint64_t>(cr, kCrCaps1, c.caps1);
        // Pointers swapped without taking references: the original ones keep theirs while the process runs
        // as root, and they are put back at exit (ExitToSystem), so every count ends where it started.
        Store<uint64_t>(fd, kFdCdir, c.cdir);
        Store<uint64_t>(fd, kFdRdir, c.rdir);
        Store<uint64_t>(fd, kFdJdir, c.jdir);
    }
    else
        return 0;
    rq->result = 0;
    return 0;
}

// The HEN's kexec: system call 11 with (function, argument).
__attribute__((naked, noinline)) int Kexec(void *, void *)
{
    __asm__ volatile("mov $11, %eax\n\t"
                     "mov %rcx, %r10\n\t"
                     "syscall\n\t"
                     "ret");
}

bool Run(KernelRequest &rq)
{
    rq.result = -1;
    Kexec((void *)&KernelCredOp, &rq);
    return rq.result == 0;
}
} // namespace

bool SandboxGetCred(SandboxCred &out)
{
    KernelRequest rq;
    memset(&rq, 0, sizeof(rq));
    rq.op = OP_GET;
    if (!Run(rq))
        return false;
    out = rq.cred;
    return true;
}

bool SandboxMakeRoot(SandboxCred &cred)
{
    KernelRequest rq;
    memset(&rq, 0, sizeof(rq));
    rq.op = OP_FIND_ROOT;
    if (!Run(rq))
        return false;
    cred.uid = cred.ruid = cred.svuid = cred.rgid = cred.svgid = 0;
    cred.prison = rq.cred.prison;
    cred.cdir = cred.rdir = cred.jdir = rq.cred.rdir;
    cred.authId = 0x3801000000000013ULL; // SceSysCore's auth id: system libraries (AppInstUtil, BGFT) accept the calls
    cred.caps0 = cred.caps1 = ~0ULL;
    return true;
}

bool SandboxSetCred(const SandboxCred &cred)
{
    KernelRequest rq;
    memset(&rq, 0, sizeof(rq));
    rq.op = OP_SET;
    rq.cred = cred;
    return Run(rq);
}
