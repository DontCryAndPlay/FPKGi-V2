#pragma once

// The size of a trailer, from the catalog or the server's Content-Range. The stream reader tracks one state byte per 1 MB block of it, so
// nothing the network says may ask for more than kMaxVideoBytes. Pure code: tests/vdec_mp4_test.cpp.
#include <stdint.h>
#include <stdlib.h>
#include <string>

const uint64_t kMaxVideoBytes = 4ULL << 30;

// A size that can be believed: 0 (unknown) when it is over kMaxVideoBytes.
inline uint64_t SaneVideoSize(uint64_t size)
{
    return size > kMaxVideoBytes ? 0 : size;
}

// The total of "Content-Range: bytes 0-1048575/41234567" in the response headers; `fallback` when there is no such header. 0 when over the cap.
inline uint64_t ContentRangeTotal(const std::string &headers, uint64_t fallback)
{
    size_t at = headers.find("Content-Range:");
    if (at == std::string::npos)
        at = headers.find("content-range:");
    size_t slash = at == std::string::npos ? std::string::npos : headers.find('/', at);
    return SaneVideoSize(slash == std::string::npos ? fallback : strtoull(headers.c_str() + slash + 1, nullptr, 10));
}
