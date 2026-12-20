#pragma once

#include <atomic>
#include <stddef.h>
#include <stdint.h>

struct NetTrace
{
    std::atomic<int64_t> selectUs{0}, selectCalls{0};
    std::atomic<int64_t> readUs{0}, readCalls{0}, readBytes{0};
    std::atomic<int64_t> sslReadUs{0}, sslReadCalls{0};
    std::atomic<int64_t> selectsSkipped{0}; // answered from the read-ahead buffer, no syscall
    // Read-ahead for the connection's socket (owned by its thread): PolarSSL reads each TLS record
    // in two small read()s (header, body; ~1.9 KB on average), one select + read per record. One
    // read() of up to 64 KB fills this, and select/read are answered from it while it has data.
    int raFd = -1;
    char *raBuf = nullptr;
    size_t raPos = 0, raLen = 0;
    int checkedFd = -1;
    bool checkedIsSocket = false;
};

// The calling thread's select/read/ssl_read calls are timed into trace (nullptr: stop).
void NetTraceSetCurrent(NetTrace *trace);
// download_options.txt read_ahead=0 turns the socket read-ahead off (set before the connections start).
void NetTraceSetReadAhead(bool on);
// The socket the calling connection thread last read from (-1 if none).
int NetTraceCurrentSocket();
