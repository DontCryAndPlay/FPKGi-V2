#pragma once

#include <stdint.h>

// Leaving the app sandbox on a jailbroken PS4 (GoldHEN / HEN: their kexec system call 11 runs a function of
// ours in kernel mode). The process's own credentials are read and written in place; root credentials take
// init's (pid 1) prison and root directory. Kernel structure offsets are FreeBSD 9 / PS4 ones, the same on
// every firmware FPKGi V2 runs on (5.05 - 11.xx). Written for FPKGi V2 (GPL-2.0).
struct SandboxCred
{
    uint32_t uid = 0, ruid = 0, svuid = 0, rgid = 0, svgid = 0;
    uint64_t prison = 0;               // struct prison *
    uint64_t cdir = 0, rdir = 0, jdir = 0; // struct vnode * (current, root, jail directories)
    uint64_t authId = 0, caps0 = 0, caps1 = 0; // Sony's fields after the FreeBSD ucred (auth id, capabilities)
};

bool SandboxGetCred(SandboxCred &out);
// Turns cred into root: uid/gid 0, init's prison and root vnode, the system's authid and every capability.
bool SandboxMakeRoot(SandboxCred &cred);
bool SandboxSetCred(const SandboxCred &cred);
