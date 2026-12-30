// SPDX-License-Identifier: GPL-3.0-or-later
// The sound DSP's tone generator: key clicks and dial tones.
//
// It takes message F3/00, big-endian words from byte 10 on: flags (bit 0 start, else stop; bits 2-4 the wave, 0 sine, 2
// square; bits 5-7 the envelope, 7 the message's), level, four frequencies in quarter hertz, four envelope words
// (start, rise, hold, release: high byte the level, low byte the time in ms).
#include "dev.h"

#define RATE        48000u

static const int16_t SINE[257] = {
    0, 201, 402, 603, 804, 1005, 1206, 1407, 1608, 1809, 2009, 2210, 2410, 2611, 2811, 3012,
    3212, 3412, 3612, 3811, 4011, 4210, 4410, 4609, 4808, 5007, 5205, 5404, 5602, 5800, 5998, 6195,
    6393, 6590, 6786, 6983, 7179, 7375, 7571, 7767, 7962, 8157, 8351, 8545, 8739, 8933, 9126, 9319,
    9512, 9704, 9896, 10087, 10278, 10469, 10659, 10849, 11039, 11228, 11417, 11605, 11793, 11980, 12167, 12353,
    12539, 12725, 12910, 13094, 13279, 13462, 13645, 13828, 14010, 14191, 14372, 14553, 14732, 14912, 15090, 15269,
    15446, 15623, 15800, 15976, 16151, 16325, 16499, 16673, 16846, 17018, 17189, 17360, 17530, 17700, 17869, 18037,
    18204, 18371, 18537, 18703, 18868, 19032, 19195, 19357, 19519, 19680, 19841, 20000, 20159, 20317, 20475, 20631,
    20787, 20942, 21096, 21250, 21403, 21554, 21705, 21856, 22005, 22154, 22301, 22448, 22594, 22739, 22884, 23027,
    23170, 23311, 23452, 23592, 23731, 23870, 24007, 24143, 24279, 24413, 24547, 24680, 24811, 24942, 25072, 25201,
    25329, 25456, 25582, 25708, 25832, 25955, 26077, 26198, 26319, 26438, 26556, 26674, 26790, 26905, 27019, 27133,
    27245, 27356, 27466, 27575, 27683, 27790, 27896, 28001, 28105, 28208, 28310, 28411, 28510, 28609, 28706, 28803,
    28898, 28992, 29085, 29177, 29268, 29358, 29447, 29534, 29621, 29706, 29791, 29874, 29956, 30037, 30117, 30195,
    30273, 30349, 30424, 30498, 30571, 30643, 30714, 30783, 30852, 30919, 30985, 31050, 31113, 31176, 31237, 31297,
    31356, 31414, 31470, 31526, 31580, 31633, 31685, 31736, 31785, 31833, 31880, 31926, 31971, 32014, 32057, 32098,
    32137, 32176, 32213, 32250, 32285, 32318, 32351, 32382, 32412, 32441, 32469, 32495, 32521, 32545, 32567, 32589,
    32609, 32628, 32646, 32663, 32678, 32692, 32705, 32717, 32728, 32737, 32745, 32752, 32757, 32761, 32765, 32766,
    32767
};

static struct {
    uint32_t flags, level, f[4], w[4];
    int fresh;                          // a request the generator has not taken: it looks between two frames of 10 ms
} g_ask;
static struct {
    uint32_t state;                     // 0 idle, 1 sounding, 2 the silent frame that ends a tone
    uint32_t half, n, square, level, step[4], ph[4], w[4];
    int32_t stage, cnt, inc, env, done, rel;
} g_tone;

// the envelopes the DSP holds, for flags bits 5-7 = 0..6
static const uint16_t SETS[7][4] = {
    { 0x0000, 0xFF00, 0xFF00, 0x0000 }, { 0x0000, 0xFF00, 0xFF00, 0x000A }, { 0x0000, 0xFF0A, 0xFF00, 0x0014 },
    { 0x0000, 0xFF02, 0x9A64, 0x0032 }, { 0x0000, 0xFF00, 0x0096, 0x0000 }, { 0x0000, 0xFF28, 0x3432, 0x001E },
    { 0x0000, 0xFF0A, 0x3405, 0x0003 },
};

void tone_ask(const uint8_t *r, uint32_t n)
{
    if (n < 30u)
        return;
    g_ask.flags = be16(r + 10);
    g_ask.level = be16(r + 12);
    for (uint32_t i = 0; i < 4; i++) {
        g_ask.f[i] = be16(r + 14 + 2 * i);
        g_ask.w[i] = be16(r + 22 + 2 * i);
    }
    g_ask.fresh = 1;
    snd_wake();
}

static void tone_take(void)
{
    uint32_t i, set = g_ask.flags >> 5 & 7u;

    if (!g_ask.fresh)
        return;
    if (!(g_ask.flags & 1u) || g_tone.state) {      // a stop, or a start while one sounds: let that one go first
        if (g_tone.state == 1u && !g_tone.rel) {
            g_tone.stage = 3;
            g_tone.cnt = 0;
            g_tone.rel = 1;
        }
        if (!(g_ask.flags & 1u))
            g_ask.fresh = 0;
        return;
    }
    g_ask.fresh = 0;
    memset(&g_tone, 0, sizeof g_tone);
    g_tone.state = 1;
    g_tone.level = g_ask.level;
    g_tone.square = (g_ask.flags >> 2 & 7u) == 2u;
    for (i = 0; i < 4; i++)
        g_tone.w[i] = set == 7u ? g_ask.w[i] : SETS[set][i];
    for (i = 0; i < 4 && g_ask.f[i]; i++) {
        g_tone.step[i] = (uint32_t)(((uint64_t)g_ask.f[i] << 32) / (4u * RATE));
        g_tone.ph[i] = 0x40000000u;     // they start at their peak
    }
    g_tone.n = i;
}

static void tone_load(uint32_t k)
{
    int32_t target = (int32_t)(g_tone.w[k] >> 1 & 0x7F80u), ms = (int32_t)(g_tone.w[k] & 0xFFu);

    if (ms) {
        g_tone.cnt = ms * 16;           // the envelope moves at 16 kHz
        g_tone.inc = (target - g_tone.env) / g_tone.cnt - 1;
    } else {
        g_tone.env = target;
        g_tone.inc = 0;
        g_tone.cnt = k == 2 ? 0xFFFF : 0;
    }
}

static int32_t tone_env(void)
{
    if (!g_tone.cnt) {
        if (g_tone.stage < 2) {
            tone_load((uint32_t)g_tone.stage++);
        } else if (g_tone.stage == 2) {
            tone_load(2);
        } else {
            tone_load(3);
            if (!g_tone.env || !g_tone.cnt) {   // silent, or a release that takes no time
                g_tone.env = 0;
                g_tone.done = 1;
                g_tone.cnt = 0x7FFE;
            }
        }
    }
    g_tone.env += g_tone.inc;
    if (g_tone.env < 0)
        g_tone.env = 0;
    if (g_tone.cnt)
        g_tone.cnt--;
    return g_tone.env;
}

static int32_t sine(uint32_t ph)
{
    uint32_t i = ph >> 22 & 0xFFu;

    i = ph & 0x40000000u ? 256u - i : i;
    return ph & 0x80000000u ? -SINE[i] : SINE[i];
}

static int32_t waves(void)              // the frequencies of one frame together
{
    int32_t v = 0;

    for (uint32_t k = 0; k < g_tone.n; k++) {
        int32_t x = sine(g_tone.ph[k]);

        if (g_tone.square)
            x = x < 0 ? -0x7FFF : 0x7FFF;
        v += (int32_t)g_tone.level * x >> (k ? 17 : 16);
        g_tone.ph[k] += g_tone.step[k];
    }
    return v > 32767 ? 32767 : v < -32767 ? -32767 : v;
}

static void sound(int32_t (*mix)[2], uint32_t frames)
{
    int32_t e0 = g_tone.env;

    for (uint32_t i = 0; i < frames; i += 3) {
        int32_t e1 = tone_env();

        for (uint32_t j = 0; j < 3; j++) {
            int32_t v = waves() * (e0 + (e1 - e0) * (int32_t)(j + 1) / 3) >> 15;

            mix[i + j][0] += v;
            mix[i + j][1] += v;
        }
        e0 = e1;
    }
}

int tone_step(int32_t (*mix)[2], uint32_t frames)
{
    if (!g_tone.half)
        tone_take();
    if (g_tone.state == 1u)
        sound(mix, frames);
    g_tone.half ^= 1u;
    if (!g_tone.half) {
        if (g_tone.state == 2u)
            g_tone.state = 0;
        else if (g_tone.done)
            g_tone.state = 2;
    }
    if (!g_tone.state && !g_ask.fresh)
        g_tone.half = 0;
    return g_tone.state || g_ask.fresh;
}

void tone_reset(void)
{
    memset(&g_tone, 0, sizeof g_tone);
    g_ask.fresh = 0;
}
