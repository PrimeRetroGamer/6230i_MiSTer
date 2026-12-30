// SPDX-License-Identifier: GPL-3.0-or-later
// What the 6230i's sound DSP plays, as 48 kHz stereo, 5 ms at a time: the tones (tone.c) and the music (music.c) mixed.
// plat_audio() takes the frames. Ringtones and games' MIDI come as music: the phone has its own synthesiser.
#include "dev.h"

#define STEP        (HZ / 200u)         // 5 ms
#define FRAMES      240u                // in a step

static int32_t g_mix[FRAMES][2];
static uint64_t g_at;                   // when the next step is due
static int g_busy;

void snd_wake(void)
{
    if (!g_busy)
        g_at = g_now;
    g_busy = 1;
}

void snd_run(void)
{
    int16_t out[FRAMES][2];
    int busy;

    if (!g_busy || g_now < g_at)
        return;
    if (g_now - g_at > HZ / 10u)
        g_at = g_now;                   // the monitor was held up: no use in catching up
    memset(g_mix, 0, sizeof g_mix);
    busy = tone_step(g_mix, FRAMES) | music_step(g_mix, FRAMES);
    for (uint32_t i = 0; i < FRAMES; i++)
        for (uint32_t k = 0; k < 2; k++) {
            int32_t v = g_mix[i][k];

            out[i][k] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
    if (busy)
        plat_audio(&out[0][0], FRAMES);
    g_busy = busy;
    g_at += STEP;
}

uint64_t snd_next(void) { return g_busy ? g_at : NEVER; }

void snd_reset(void)
{
    music_reset();
    tone_reset();
    g_busy = 0;
}
