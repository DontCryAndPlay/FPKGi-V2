// Host test for src/pacer.hpp: 60 fps content on a 59.94 Hz display, a slow decoder, a seek, a clock jump.
#include "../src/pacer.hpp"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>

static int s_failed = 0;
#define CHECK(cond)                                                      \
    do                                                                   \
    {                                                                    \
        if (!(cond))                                                     \
        {                                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            s_failed++;                                                  \
        }                                                                \
    } while (0)

struct Sim
{
    Pacer pacer;
    bool ready[5] = {false, false, false, false, false};
    int64_t pts[5] = {0, 0, 0, 0, 0};
    int shown = 0, repeats = 0, drops = 0, lastShown = -1;
    int64_t maxErr = 0; // |display time - frame's due time| of the frames shown, in ms, once the clock is set

    // A decoded frame goes into a free slot (when there is one).
    bool Push(int64_t framePts)
    {
        for (int i = 0; i < 5; i++)
            if (!ready[i])
            {
                ready[i] = true;
                pts[i] = framePts;
                return true;
            }
        return false;
    }
    void Vblank(int64_t displayMs)
    {
        bool dropped[5];
        int c = pacer.Pick(ready, pts, 5, displayMs, dropped);
        for (int i = 0; i < 5; i++)
            if (dropped[i])
            {
                ready[i] = false;
                drops++;
            }
        if (c < 0)
        {
            repeats++;
            return;
        }
        ready[c] = false;
        shown++;
        lastShown = (int)pts[c];
    }
};

int main()
{
    // 1. 60 fps source (pts every 16.667 ms), 59.94 Hz display, the decoder ahead of the display by two frames: every vblank shows a new
    //    frame, except one repeat or drop now and then (the two rates differ by 0.1%: 1 in ~1000).
    {
        Sim s;
        const double framePeriod = 1000.0 / 60, vblank = 1001.0 / 60 / 1.0; // 16.683
        double nextVb = 100;
        int produced = 0;
        for (int step = 0; step < 6000; step++)
        {
            while (s.Push((int64_t)(produced * framePeriod + 0.5)) && produced < 6100)
                produced++;
            s.Vblank((int64_t)nextVb);
            nextVb += vblank;
        }
        printf("60 fps on 59.94 Hz: %d shown, %d repeats, %d dropped\n", s.shown, s.repeats, s.drops);
        CHECK(s.repeats <= 6);
        CHECK(s.drops <= 8);
        CHECK(s.shown > 5980);
    }
    // 2. A 30 fps source on that display: every second vblank repeats, nothing is dropped.
    {
        Sim s;
        const double framePeriod = 1000.0 / 30, vblank = 1001.0 / 60;
        double nextVb = 100;
        int produced = 0;
        for (int step = 0; step < 3000; step++)
        {
            while (s.Push((int64_t)(produced * framePeriod + 0.5)) && produced < 1600)
                produced++;
            s.Vblank((int64_t)nextVb);
            nextVb += vblank;
        }
        printf("30 fps on 59.94 Hz: %d shown, %d repeats, %d dropped\n", s.shown, s.repeats, s.drops);
        CHECK(s.drops == 0);
        CHECK(abs(s.shown - 1500) < 8 && abs(s.repeats - 1500) < 8);
    }
    // 3. A decoder that delivers 40 fps of a 60 fps clip: the clock follows (slow motion): repeats, no burst of drops after a gap.
    {
        Sim s;
        const double vblank = 1001.0 / 60;
        double nextVb = 100, nextFrameAt = 100;
        int produced = 0;
        for (int step = 0; step < 3000; step++)
        {
            while (nextFrameAt <= nextVb && s.Push((int64_t)(produced * (1000.0 / 60) + 0.5)))
            {
                produced++;
                nextFrameAt += 1000.0 / 40;
            }
            s.Vblank((int64_t)nextVb);
            nextVb += vblank;
        }
        printf("40 fps decoder: %d shown, %d repeats, %d dropped\n", s.shown, s.repeats, s.drops);
        CHECK(s.drops < 30);
        CHECK(s.shown > 1900 && s.shown < 2100);
    }
    // 4. A seek: after Rebase the next frame (far away in time) is shown at once and the clock continues from it.
    {
        Sim s;
        for (int i = 0; i < 3; i++)
            s.Push(i * 17);
        s.Vblank(1000);
        s.Vblank(1017);
        for (int i = 0; i < 5; i++)
            s.ready[i] = false;
        s.pacer.Rebase();
        s.Push(60000);
        s.Push(60017);
        s.Vblank(1100);
        CHECK(s.lastShown == 60000);
        s.Vblank(1117);
        CHECK(s.lastShown == 60017);
    }
    // 5. A frame arriving more than 100 ms late rebases the clock instead of dropping what follows.
    {
        Sim s;
        s.Push(0);
        s.Vblank(1000);
        CHECK(s.lastShown == 0);
        s.Push(17);
        s.Push(33);
        s.Push(50);
        s.Vblank(1500); // half a second later: the clock is far ahead of these frames
        CHECK(s.lastShown == 50 && s.drops == 2);
        s.Push(67);
        s.Vblank(1517);
        CHECK(s.lastShown == 67); // continues on the rebased clock: no more drops
        CHECK(s.drops == 2);
    }
    if (s_failed)
        return 1;
    printf("pacer_test: ok\n");
    return 0;
}
