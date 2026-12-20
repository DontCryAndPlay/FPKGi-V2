// Per-connection timing of the TLS read path (diagnostics): time in select() (curl's waits),
// read() (PolarSSL's net_recv) and ssl_read() (decrypt + the reads under it), for the threads
// that registered a NetTrace with NetTraceSetCurrent. The Makefile wraps the three symbols.
#include "net_trace.hpp"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

namespace
{
pthread_key_t s_key;
bool s_readAhead = true;
pthread_once_t s_once = PTHREAD_ONCE_INIT;

void MakeKey()
{
    pthread_key_create(&s_key, nullptr);
}

inline NetTrace *Current()
{
    pthread_once(&s_once, MakeKey);
    return (NetTrace *)pthread_getspecific(s_key);
}

inline int64_t Us()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}
} // namespace

int NetTraceCurrentSocket()
{
    NetTrace *t = Current();
    if (!t)
        return -1;
    if (t->raFd >= 0)
        return t->raFd;
    return t->checkedIsSocket ? t->checkedFd : -1;
}

void NetTraceSetReadAhead(bool on)
{
    s_readAhead = on;
}

void NetTraceSetCurrent(NetTrace *trace)
{
    pthread_once(&s_once, MakeKey);
    NetTrace *old = (NetTrace *)pthread_getspecific(s_key);
    if (old && old != trace)
    {
        free(old->raBuf); // the connection's thread is done with it
        old->raBuf = nullptr;
        old->raFd = -1;
        old->raPos = old->raLen = 0;
    }
    pthread_setspecific(s_key, trace);
}

extern "C" {
int __real_select(int, fd_set *, fd_set *, fd_set *, struct timeval *);
ssize_t __real_read(int, void *, size_t);
int __real_close(int);
int __real_ssl_read(void *ssl, unsigned char *buf, size_t len);

int __wrap_select(int n, fd_set *r, fd_set *w, fd_set *e, struct timeval *tv)
{
    NetTrace *t = Current();
    if (!t)
        return __real_select(n, r, w, e, tv);
    if (t->raFd >= 0 && t->raFd < n && t->raPos < t->raLen && r && FD_ISSET(t->raFd, r))
    {
        // Buffered bytes are waiting: the socket counts as readable now.
        if (w)
            FD_ZERO(w);
        if (e)
            FD_ZERO(e);
        FD_ZERO(r);
        FD_SET(t->raFd, r);
        t->selectsSkipped.fetch_add(1, std::memory_order_relaxed);
        return 1;
    }
    int64_t start = Us();
    int ret = __real_select(n, r, w, e, tv);
    t->selectUs.fetch_add(Us() - start, std::memory_order_relaxed);
    t->selectCalls.fetch_add(1, std::memory_order_relaxed);
    return ret;
}

ssize_t __wrap_read(int fd, void *buf, size_t len)
{
    NetTrace *t = Current();
    if (!t)
        return __real_read(fd, buf, len);
    if (fd != t->checkedFd)
    {
        // Not fstat/S_ISSOCK: the toolchain's struct stat doesn't match the kernel's.
        int type = 0;
        socklen_t len = sizeof(type);
        t->checkedFd = fd;
        t->checkedIsSocket = getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) == 0;
    }
    if (!t->checkedIsSocket || !s_readAhead)
    {
        int64_t start = Us();
        ssize_t ret = __real_read(fd, buf, len);
        t->readUs.fetch_add(Us() - start, std::memory_order_relaxed);
        t->readCalls.fetch_add(1, std::memory_order_relaxed);
        if (ret > 0)
            t->readBytes.fetch_add(ret, std::memory_order_relaxed);
        return ret;
    }
    if (t->raFd != fd)
    {
        t->raFd = fd; // another connection: whatever was buffered belonged to a closed one
        t->raPos = t->raLen = 0;
    }
    if (t->raPos >= t->raLen)
    {
        const size_t kReadAhead = 64 * 1024;
        if (!t->raBuf)
            t->raBuf = (char *)malloc(kReadAhead);
        if (!t->raBuf)
            return __real_read(fd, buf, len);
        int64_t start = Us();
        ssize_t got = __real_read(fd, t->raBuf, kReadAhead);
        t->readUs.fetch_add(Us() - start, std::memory_order_relaxed);
        t->readCalls.fetch_add(1, std::memory_order_relaxed);
        if (got <= 0)
            return got; // EOF / EAGAIN / error, errno untouched
        t->readBytes.fetch_add(got, std::memory_order_relaxed);
        t->raPos = 0;
        t->raLen = (size_t)got;
    }
    size_t n = t->raLen - t->raPos < len ? t->raLen - t->raPos : len;
    memcpy(buf, t->raBuf + t->raPos, n);
    t->raPos += n;
    return (ssize_t)n;
}

int __wrap_close(int fd)
{
    NetTrace *t = Current();
    if (t)
    {
        if (t->raFd == fd)
        {
            t->raFd = -1;
            t->raPos = t->raLen = 0;
        }
        if (t->checkedFd == fd)
            t->checkedFd = -1;
    }
    return __real_close(fd);
}

int __wrap_ssl_read(void *ssl, unsigned char *buf, size_t len)
{
    NetTrace *t = Current();
    if (!t)
        return __real_ssl_read(ssl, buf, len);
    int64_t start = Us();
    int ret = __real_ssl_read(ssl, buf, len);
    t->sslReadUs.fetch_add(Us() - start, std::memory_order_relaxed);
    t->sslReadCalls.fetch_add(1, std::memory_order_relaxed);
    return ret;
}
}
