#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__x86_64__) || defined(__i386__)
#include <smmintrin.h>
#endif

// Copies from memory the CPU reads slowly (write-combined: the decoder's frames in WC_GARLIC) into ordinary cached memory. SSE4.1 streaming
// loads (MOVNTDQA) pull a whole 64-byte line into the CPU's streaming buffer, four loads per line, which is the only way to read WC memory
// at a useful speed. src must be 16-byte aligned for the vector part and dst 16-byte aligned; the tail (less than 64 bytes) and any other
// alignment go through memcpy.
#if defined(__x86_64__) || defined(__i386__)
__attribute__((target("sse4.1"))) inline void StreamCopy(uint8_t *dst, const uint8_t *src, size_t bytes)
{
    if ((((uintptr_t)src | (uintptr_t)dst) & 15) != 0)
    {
        memcpy(dst, src, bytes);
        return;
    }
    size_t lines = bytes / 64;
    __m128i *d = (__m128i *)dst;
    __m128i *s = (__m128i *)(void *)src;
    for (size_t i = 0; i < lines; i++, d += 4, s += 4)
    {
        __m128i a = _mm_stream_load_si128(s), b = _mm_stream_load_si128(s + 1), c = _mm_stream_load_si128(s + 2),
                e = _mm_stream_load_si128(s + 3);
        _mm_store_si128(d, a);
        _mm_store_si128(d + 1, b);
        _mm_store_si128(d + 2, c);
        _mm_store_si128(d + 3, e);
    }
    size_t done = lines * 64;
    if (done < bytes)
        memcpy(dst + done, src + done, bytes - done);
}
#else
inline void StreamCopy(uint8_t *dst, const uint8_t *src, size_t bytes)
{
    memcpy(dst, src, bytes);
}
#endif
