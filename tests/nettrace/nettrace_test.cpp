// Host test of the socket read-ahead in src/net_trace.cpp: a sender writes TLS-like records
// (5-byte header + body) in bursts; the reader does what PolarSSL + curl do (select, then read the
// header, then the body). Every byte must arrive in order, and select must report the socket readable
// while bytes wait in the read-ahead buffer (otherwise this test hangs on the last records).
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include "../../src/net_trace.hpp"

extern "C" int ssl_read(void *, unsigned char *, size_t) { return 0; }

static bool ReadFull(int fd, unsigned char *buf, size_t len)
{
    size_t got = 0;
    while (got < len)
    {
        fd_set r;
        FD_ZERO(&r);
        FD_SET(fd, &r);
        struct timeval tv = {5, 0};
        if (select(fd + 1, &r, nullptr, nullptr, &tv) <= 0)
            return false; // would have stalled with bytes in the buffer
        ssize_t n = read(fd, buf + got, len - got);
        if (n <= 0)
            return false;
        got += n;
    }
    return true;
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    const int kRecords = 3000;
    std::vector<unsigned char> sent;
    std::thread sender([&] {
        std::vector<unsigned char> burst;
        srand(1);
        for (int i = 0; i < kRecords; i++)
        {
            int len = 100 + (i * 7919) % 4000;
            unsigned char hdr[5] = {23, 3, 3, (unsigned char)(len >> 8), (unsigned char)len};
            burst.insert(burst.end(), hdr, hdr + 5);
            for (int k = 0; k < len; k++)
                burst.push_back((unsigned char)(i + k));
            if (burst.size() > 30000 || i == kRecords - 1)
            {
                (void)!write(sv[0], burst.data(), burst.size());
                burst.clear();
                usleep(200);
            }
        }
    });
    NetTrace trace;
    NetTraceSetCurrent(&trace);
    srand(1);
    for (int i = 0; i < kRecords; i++)
    {
        unsigned char hdr[5];
        if (!ReadFull(sv[1], hdr, 5))
            return printf("header %d: stalled or failed\n", i), 1;
        int len = hdr[3] << 8 | hdr[4];
        std::vector<unsigned char> body(len);
        if (!ReadFull(sv[1], body.data(), len))
            return printf("body %d: stalled or failed\n", i), 1;
        int want = 100 + (i * 7919) % 4000;
        if (len != want)
            return printf("record %d: length %d, expected %d\n", i, len, want), 1;
        for (int k = 0; k < len; k++)
            if (body[k] != (unsigned char)(i + k))
                return printf("record %d: wrong byte at %d\n", i, k), 1;
    }
    sender.join();
    close(sv[1]);
    NetTraceSetCurrent(nullptr);
    printf("read-ahead OK: %lld reads (avg %lld B), %lld selects answered from the buffer\n", (long long)trace.readCalls.load(),
           (long long)(trace.readBytes.load() / (trace.readCalls.load() ? trace.readCalls.load() : 1)),
           (long long)trace.selectsSkipped.load());
    return 0;
}
