#include "uisound.hpp"
#include "config.hpp"
#include "log.hpp"
#include "threads.hpp"
#include "util.hpp"

#include <math.h>
#include <stdint.h>
#include <string.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <vector>
#include <orbis/AudioOut.h>

namespace
{
const int kRate = 48000, kGrain = 256;

struct Note
{
    float freq, startMs, lengthMs, attackMs, decayMs, gain;
};

// Sum of sine notes, each with a short linear attack and an exponential decay, cut at its length with a 3 ms fade; mono 16-bit.
std::vector<int16_t> Synth(const std::vector<Note> &notes, float totalMs)
{
    size_t n = (size_t)(totalMs * kRate / 1000.0f);
    std::vector<float> acc(n, 0.0f);
    for (const Note &nt : notes)
    {
        size_t from = (size_t)(nt.startMs * kRate / 1000.0f), len = (size_t)(nt.lengthMs * kRate / 1000.0f);
        for (size_t i = 0; i < len && from + i < n; i++)
        {
            float t = (float)i / kRate * 1000.0f; // ms
            float env = (t < nt.attackMs ? t / nt.attackMs : 1.0f) * expf(-t / nt.decayMs);
            float tail = nt.lengthMs - t;
            if (tail < 3.0f)
                env *= tail / 3.0f;
            acc[from + i] += nt.gain * env * sinf(2.0f * 3.14159265f * nt.freq * (float)i / kRate);
        }
    }
    std::vector<int16_t> out(n);
    for (size_t i = 0; i < n; i++)
    {
        float v = acc[i] > 1.0f ? 1.0f : acc[i] < -1.0f ? -1.0f : acc[i];
        out[i] = (int16_t)(v * 32000.0f);
    }
    return out;
}

std::vector<int16_t> s_sounds[UISND_START + 1];

void MakeSounds()
{
    // move: a soft high tick
    s_sounds[UISND_MOVE] = Synth({{1568, 0, 30, 1, 7, 0.16f}, {3136, 0, 20, 1, 4, 0.04f}}, 32);
    // confirm: two rising notes
    s_sounds[UISND_CONFIRM] = Synth({{880, 0, 70, 2, 30, 0.20f}, {1319, 45, 110, 2, 45, 0.20f}}, 160);
    // back: two falling notes
    s_sounds[UISND_BACK] = Synth({{1175, 0, 60, 2, 25, 0.17f}, {784, 40, 90, 2, 35, 0.17f}}, 135);
    // open: a quick three-note arpeggio
    s_sounds[UISND_OPEN] = Synth({{659, 0, 120, 2, 50, 0.13f}, {988, 35, 120, 2, 50, 0.13f}, {1319, 70, 150, 2, 60, 0.13f}}, 225);
    // error: two low beats, slightly detuned
    s_sounds[UISND_ERROR] = Synth({{311, 0, 110, 3, 60, 0.20f}, {329, 0, 110, 3, 60, 0.12f}, {311, 140, 130, 3, 70, 0.20f}, {329, 140, 130, 3, 70, 0.12f}},
                                  280);
    // start: a soft major chord that swells and fades
    s_sounds[UISND_START] = Synth({{523, 0, 900, 70, 350, 0.09f}, {659, 40, 860, 70, 350, 0.08f}, {784, 80, 820, 70, 350, 0.08f},
                                   {1047, 120, 780, 70, 300, 0.05f}},
                                  920);
}

struct Voice
{
    const std::vector<int16_t> *pcm;
    size_t pos;
};

std::mutex s_lock;
std::condition_variable s_wake;
std::vector<Voice> s_voices;
std::atomic<bool> s_muted(false);
bool s_started = false, s_failed = false;
int64_t s_lastMoveMs = 0;

void MixLoop()
{
    sceAudioOutInit();
    int port = sceAudioOutOpen(0xFF, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, kGrain, kRate, ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
    LogFmt(port >= 0 ? LOG_INFO : LOG_WARN, "UI sounds: AudioOut port -> 0x%08X", (unsigned)port);
    if (port < 0)
    {
        std::lock_guard<std::mutex> lock(s_lock);
        s_failed = true;
        s_voices.clear();
        return;
    }
    std::vector<int16_t> block(kGrain * 2);
    for (;;)
    {
        {
            std::unique_lock<std::mutex> lock(s_lock);
            s_wake.wait(lock, [] { return !s_voices.empty(); });
        }
        // Play until every voice ended, then one block of silence so the port's last block isn't cut.
        bool any = true;
        while (any)
        {
            float gain = g_config.uiSoundsVolume / 100.0f;
            memset(block.data(), 0, block.size() * sizeof(int16_t));
            {
                std::lock_guard<std::mutex> lock(s_lock);
                for (size_t k = 0; k < kGrain; k++)
                {
                    int sum = 0;
                    for (Voice &v : s_voices)
                        if (v.pos < v.pcm->size())
                            sum += (*v.pcm)[v.pos++];
                    int s = (int)(sum * gain);
                    s = s > 32767 ? 32767 : s < -32768 ? -32768 : s;
                    block[2 * k] = block[2 * k + 1] = (int16_t)s;
                }
                for (size_t i = 0; i < s_voices.size();)
                    if (s_voices[i].pos >= s_voices[i].pcm->size())
                        s_voices.erase(s_voices.begin() + i);
                    else
                        i++;
                any = !s_voices.empty();
            }
            sceAudioOutOutput(port, block.data());
        }
        memset(block.data(), 0, block.size() * sizeof(int16_t));
        sceAudioOutOutput(port, block.data());
    }
}
} // namespace

void UiSoundSetMuted(bool muted)
{
    s_muted = muted;
    if (muted)
    {
        std::lock_guard<std::mutex> lock(s_lock);
        s_voices.clear();
    }
}

void UiSoundPlay(UiSound s)
{
    if (!g_config.uiSounds || g_config.uiSoundsVolume <= 0 || s_muted)
        return;
    int64_t now = NowMs();
    std::lock_guard<std::mutex> lock(s_lock);
    if (s_failed)
        return;
    if (s == UISND_MOVE)
    {
        if (now - s_lastMoveMs < 70)
            return; // a held direction: at most ~14 ticks a second
        s_lastMoveMs = now;
    }
    if (!s_started)
    {
        s_started = true;
        MakeSounds();
        if (!StartThread("ui sounds", MixLoop, 128 * 1024))
        {
            s_failed = true;
            return;
        }
    }
    if (s_voices.size() >= 4)
        s_voices.erase(s_voices.begin()); // the oldest gives way
    s_voices.push_back(Voice{&s_sounds[s], 0});
    s_wake.notify_one();
}
