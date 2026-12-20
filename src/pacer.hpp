#pragma once

#include <stdint.h>

// Which decoded frame goes on the display at a vblank (video.cpp's ring, tested on the host in tests/pacer_test.cpp). The media clock is
// the display time minus `base`; it starts at the oldest ready frame, restarts after a pause or a seek (Rebase), and when the frame to show
// is more than kLateMs behind it (slow motion instead of a burst of drops). Each vblank shows the NEXT frame in order (the oldest ready one
// after the last shown) when its pts has come, counting kEarlyMs early as on time; it skips ahead (dropping frames) only when that frame is
// more than kSkipMs late. The hysteresis matters: content and display rates are almost equal (60 vs 59.94), so the phase drifts slowly and
// a rule "newest frame due" flips between neighbours near the edge, dropping and repeating several times in a row there.
class Pacer
{
public:
    static const int kMaxFrames = 16;
    static const int64_t kEarlyMs = 8, kSkipMs = 25, kLateMs = 100;

    void Rebase()
    {
        m_rebase = true;
        m_lastPts = INT64_MIN;
    }
    void Reset()
    {
        m_base = INT64_MIN;
        m_rebase = false;
        m_lastPts = INT64_MIN;
    }
    // Keeps the media clock on an outside one (the own player's audio as played): when the two differ by more than toleranceMs at displayMs,
    // the base moves so the clock reads mediaMs there. Does nothing before the clock has started.
    void Follow(int64_t displayMs, int64_t mediaMs, int64_t toleranceMs)
    {
        if (m_base == INT64_MIN || m_rebase)
            return;
        int64_t clock = displayMs - m_base;
        if (clock - mediaMs > toleranceMs || mediaMs - clock > toleranceMs)
            m_base = displayMs - mediaMs;
    }
    // ready[i]: frame i can be shown; pts[i] in ms. Returns the index to show, -1 when none is due (the screen keeps what it shows).
    // dropped[i] is set for ready frames that are skipped or stale (the caller frees them).
    int Pick(const bool *ready, const int64_t *pts, int n, int64_t displayMs, bool *dropped)
    {
        int succ = Next(ready, pts, n, m_lastPts, dropped, true);
        if (succ < 0)
            return -1;
        if (m_rebase || m_base == INT64_MIN)
        {
            m_base = displayMs - pts[succ];
            m_rebase = false;
        }
        int64_t clock = displayMs - m_base;
        while (clock - pts[succ] > kSkipMs)
        {
            int next = Next(ready, pts, n, pts[succ], dropped, false);
            if (next < 0)
                break;
            dropped[succ] = true;
            succ = next;
        }
        if (pts[succ] > clock + kEarlyMs)
            return -1;
        if (clock - pts[succ] > kLateMs)
            m_base = displayMs - pts[succ];
        m_lastPts = pts[succ];
        return succ;
    }

private:
    // The oldest ready frame with pts above `after`; with `clear`, `dropped` is reset and the ready frames at or below `after` are marked stale.
    static int Next(const bool *ready, const int64_t *pts, int n, int64_t after, bool *dropped, bool clear)
    {
        int best = -1;
        for (int i = 0; i < n; i++)
        {
            if (clear)
                dropped[i] = false;
            if (!ready[i])
                continue;
            if (pts[i] <= after)
            {
                if (clear)
                    dropped[i] = true; // older than what is on the screen
                continue;
            }
            if (best < 0 || pts[i] < pts[best])
                best = i;
        }
        return best;
    }

    int64_t m_base = INT64_MIN;
    int64_t m_lastPts = INT64_MIN;
    bool m_rebase = false;
};
