#pragma once

#include <atomic>
#include <stddef.h>
#include <stdint.h>

// A first-fit allocator over one block of memory, for callbacks that must not make syscalls or take mutexes (see video.cpp): a spin flag
// guards two small tables (free ranges in address order, used blocks), every block is a multiple of 64 bytes aligned as asked. Alloc
// returns nullptr when nothing fits or a table is full; Free ignores pointers that aren't live blocks.
class Arena
{
public:
    void Init(uint8_t *base, size_t size)
    {
        m_base = base;
        m_size = size;
        m_nfree = 1;
        m_free[0] = Range{0, size};
        m_nused = 0;
        m_used = m_peak = 0;
        m_failures = m_allocs = 0;
    }
    void Reset()
    {
        m_base = nullptr;
        m_size = 0;
        m_nfree = m_nused = 0;
    }
    uint8_t *Base() const { return m_base; }
    size_t Size() const { return m_size; }
    size_t Used() const { return m_used.load(); }
    size_t Peak() const { return m_peak.load(); }
    uint32_t Failures() const { return m_failures.load(); }
    uint32_t Allocs() const { return m_allocs.load(); }

    bool Contains(const void *p, size_t bytes) const
    {
        const uint8_t *q = (const uint8_t *)p;
        return m_base && q >= m_base && q + bytes <= m_base + m_size;
    }

    void *Alloc(size_t align, size_t bytes)
    {
        if (!m_base)
            return nullptr;
        if (align < 64)
            align = 64;
        bytes = (bytes + 63) & ~(size_t)63;
        if (bytes == 0)
            bytes = 64;
        void *result = nullptr;
        Lock();
        for (int i = 0; i < m_nfree && !result; i++)
        {
            Range r = m_free[i];
            uintptr_t at = ((uintptr_t)m_base + r.off + align - 1) & ~(uintptr_t)(align - 1);
            size_t start = (size_t)(at - (uintptr_t)m_base);
            if (start + bytes > r.off + r.len)
                continue;
            size_t before = start - r.off, after = r.off + r.len - (start + bytes);
            int extra = (before ? 1 : 0) + (after ? 1 : 0) - 1;
            if (m_nused >= kUsed || m_nfree + extra > kFree)
                break; // tables full
            Range keep[2];
            int nk = 0;
            if (before)
                keep[nk++] = Range{r.off, before};
            if (after)
                keep[nk++] = Range{start + bytes, after};
            if (extra > 0)
                for (int j = m_nfree - 1; j > i; j--)
                    m_free[j + 1] = m_free[j];
            else if (extra < 0)
                for (int j = i + 1; j < m_nfree; j++)
                    m_free[j - 1] = m_free[j];
            for (int j = 0; j < nk; j++)
                m_free[i + j] = keep[j];
            m_nfree += extra;
            m_used_[m_nused++] = Range{start, bytes};
            result = m_base + start;
        }
        if (result)
        {
            size_t now = m_used.fetch_add(bytes) + bytes;
            if (now > m_peak.load())
                m_peak = now;
            m_allocs++;
        }
        else
            m_failures++;
        Unlock();
        return result;
    }

    void Free(void *p)
    {
        if (!Contains(p, 1))
            return;
        size_t off = (size_t)((uint8_t *)p - m_base);
        Lock();
        for (int i = 0; i < m_nused; i++)
            if (m_used_[i].off == off)
            {
                Range r = m_used_[i];
                m_used_[i] = m_used_[--m_nused];
                m_used.fetch_sub(r.len);
                int at = 0;
                while (at < m_nfree && m_free[at].off < r.off)
                    at++;
                bool mergePrev = at > 0 && m_free[at - 1].off + m_free[at - 1].len == r.off;
                bool mergeNext = at < m_nfree && r.off + r.len == m_free[at].off;
                if (mergePrev && mergeNext)
                {
                    m_free[at - 1].len += r.len + m_free[at].len;
                    for (int j = at; j < m_nfree - 1; j++)
                        m_free[j] = m_free[j + 1];
                    m_nfree--;
                }
                else if (mergePrev)
                    m_free[at - 1].len += r.len;
                else if (mergeNext)
                {
                    m_free[at].off = r.off;
                    m_free[at].len += r.len;
                }
                else if (m_nfree < kFree)
                {
                    for (int j = m_nfree; j > at; j--)
                        m_free[j] = m_free[j - 1];
                    m_free[at] = r;
                    m_nfree++;
                }
                break;
            }
        Unlock();
    }

private:
    struct Range
    {
        size_t off, len;
    };
    static const int kUsed = 512, kFree = kUsed + 1; // free ranges never outnumber used blocks + 1: nothing is ever dropped
    void Lock()
    {
        while (m_spin.test_and_set(std::memory_order_acquire))
#if defined(__x86_64__) || defined(__i386__)
            __builtin_ia32_pause();
#else
            ;
#endif
    }
    void Unlock() { m_spin.clear(std::memory_order_release); }

    uint8_t *m_base = nullptr;
    size_t m_size = 0;
    std::atomic_flag m_spin = ATOMIC_FLAG_INIT;
    Range m_free[kFree];
    int m_nfree = 0;
    Range m_used_[kUsed];
    int m_nused = 0;
    std::atomic<size_t> m_used{0}, m_peak{0};
    std::atomic<uint32_t> m_failures{0}, m_allocs{0};
};
