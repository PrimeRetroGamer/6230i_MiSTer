// SPDX-License-Identifier: GPL-3.0-or-later
// The sound DSP's music player: MP3 and AAC files, and the AMR sound of a clip. dsp.c hands it the phone's requests.
// The phone gives the file in blocks of 42 KB, two at a time; their bytes go to n6230idec on Linux (../dec), which
// sends back the sound (n6230i_dec.h).
// Sounds of the phone itself come as PCM, in blocks of 5 KB.
//
// A block is reported when it has been heard, not when it has been read, so that the phone knows its place in the file
// when it pauses. Without a decoder, or when it stops half way or can make nothing of the file, the blocks pass in
// silence at 128 kbit/s: the phone would wait for them for ever.
//
// A sound that repeats goes on after its last block with its first, on the same stream.
//
// A clip's sound comes in frames of 20 ms and is played as it comes.
#include "dev.h"
#include "../common/n6230i_platform.h"
#include "../common/n6230i_dec.h"

#define BLOCKS      4u
#define COPY        2048u               // bytes a step (5 ms), many times what a stream needs
#define DEAF        (HZ / 2u)           // no answer from the decoder for this long
#define STUCK       (2u * HZ)           // no byte taken and no frame made for this long, with a block waiting
#define SILENT_BPS  16000u
#define TENTH       4800u               // frames

#define DEC         ((volatile struct n6230idec *)g_dec)

static struct block {
    uint32_t pa, n, tag, end;           // end: the bytes up to and with this one, from the sound's start
    int last;
} g_b[BLOCKS];                          // not yet reported, oldest first
static uint32_t g_n;
static int g_on, g_deaf;                // deaf: the decoder did not answer this stream
static uint32_t g_in, g_frames;         // bytes passed on; frames played
static uint32_t g_told, g_told_tenths;  // reported to the phone
static uint64_t g_since, g_silent;      // deaf: when the silence began, less what was heard: by bytes, by time
static uint64_t g_moved;                // when the stream last went on
static uint32_t g_seen;
static uint32_t g_lead;                 // the bytes before the first sound: tags, a cover picture
static int g_speech, g_hold;            // a clip's sound; and it is not to play now
static uint32_t g_sent;                 // its frames so far, in frames of PCM
static uint32_t g_gain = 4096;          // 4096 = 1

// The phone sends 0-9, 3 at first; how loud each is on the real one is not known: 2 dB a step here
void music_volume(uint32_t level)
{
    static const uint16_t GAIN[11] = { 410, 516, 649, 817, 1029, 1295, 1631, 2053, 2584, 3254, 4096 };

    g_gain = GAIN[level < 10u ? level : 10u];
}

static void stream(uint32_t codec)
{
    DEC->codec = codec;
    DEC->in_wr = DEC->in_end = DEC->pcm_rd = 0;
    __sync_synchronize();
    DEC->gen = DEC->gen + 1u;
}

static void from_start(uint32_t codec)
{
    stream(codec);
    g_in = g_frames = g_lead = g_told = g_told_tenths = 0;
    g_deaf = 0;
    g_since = g_moved = g_now;
}

void music_start(uint32_t codec, uint32_t rate, uint32_t channels)
{
    DEC->rate = rate;
    DEC->channels = channels;
    from_start(codec);
    g_n = 0;
    g_speech = g_hold = 0;
    g_on = 1;
    snd_wake();
}

void music_block(uint32_t pa, uint32_t bytes, uint32_t tag, int last)
{
    const struct block *before = g_n ? &g_b[g_n - 1u] : 0;
    uint32_t at = !before ? g_told : before->last ? 0 : before->end;

    if (!g_on)
        return;
    if (g_n == BLOCKS || (bytes && !plat_ram(pa, bytes))) {
        mlog("music: a block of %u at %x that cannot be played", bytes, pa);
        return;
    }
    g_b[g_n] = (struct block){ pa, bytes, tag, at + bytes, last };
    g_n++;
}

void speech_start(void)
{
    music_start(N6230IDEC_AMR, 0, 0);
    g_speech = g_hold = 1;
    g_sent = 0;
}

void speech_frame(const uint8_t *p)
{
    volatile uint32_t *ring = g_dec + (PL_DEC_IN - PL_DEC_BASE) / 4u;

    if (!g_on || !g_speech)
        return;
    for (uint32_t i = 0; i < N6230IDEC_AMR_CELL; i += 4u, g_in += 4u)
        ring[g_in % PL_DEC_IN_SIZE / 4u] = le32(p + i);
    __sync_synchronize();
    DEC->in_wr = g_in;
    g_sent += N6230IDEC_AMR_FRAMES;
}

void speech_play(int on)
{
    if (g_speech)
        g_hold = !on;
}

// Always while it is not playing: the phone sends one frame before each start and waits for its answer
int speech_room(void) { return g_on && g_speech && (g_hold || g_sent - g_frames < 8u * N6230IDEC_AMR_FRAMES); }

static int answers(void)                // 1: the decoder's words are about this stream
{
    int yes = DEC->ack == DEC->gen;

    __sync_synchronize();
    return yes;
}

static uint32_t tenths_played(void)
{
    uint32_t t = g_deaf ? (uint32_t)((g_now - g_silent) / (HZ / 10u)) : g_frames / TENTH;

    return t > g_told_tenths ? t : g_told_tenths;
}

// the stream's bytes that have been heard. The decoder counts only what it has decoded: less the share of the frames
// waiting
static uint32_t heard(void)
{
    uint32_t end = g_told, at, made, used;

    for (uint32_t i = 0; i < g_n; i++) {
        end = g_b[i].end;
        if (g_b[i].last)
            break;
    }
    if (g_deaf)
        at = (uint32_t)((g_now - g_since) * SILENT_BPS / HZ);
    else if (!answers())
        return g_told;
    else {
        made = DEC->pcm_wr;
        used = DEC->used;
        if (!made)
            g_lead = DEC->in_rd;
        at = made && used > g_lead ? g_lead + (uint32_t)((uint64_t)(used - g_lead) * g_frames / made) : g_lead;
    }
    return at > end ? end : at < g_told ? g_told : at;
}

int music_used(uint32_t *tag, uint32_t *tenths)
{
    const struct block *b = &g_b[0];
    uint32_t t;
    int last;

    if (!g_on || !g_n || g_in < b->end)
        return 0;
    if (b->last && !g_deaf ? !answers() || !DEC->done || g_frames != DEC->pcm_wr : heard() < b->end)
        return 0;
    t = tenths_played();
    *tag = b->tag;
    *tenths = t - g_told_tenths;
    g_told_tenths = t;
    g_told = b->end;
    last = b->last;
    g_n--;
    for (uint32_t i = 0; i < g_n; i++)
        g_b[i] = g_b[i + 1u];
    if (last)
        from_start(DEC->codec);         // it may repeat
    return 1;
}

void music_stop(uint32_t *bytes, uint32_t *tenths)
{
    *bytes = *tenths = 0;
    if (!g_on)
        return;
    *bytes = heard() - g_told;
    *tenths = tenths_played() - g_told_tenths;
    stream(N6230IDEC_NONE);
    g_on = 0;
    g_n = 0;
}

// The next bytes of the blocks to the decoder. The phone keeps the first byte of each 16-bit word in its high half
static void feed(void)
{
    volatile uint32_t *ring = g_dec + (PL_DEC_IN - PL_DEC_BASE) / 4u;
    uint32_t room = COPY, end = g_in;

    if (!g_deaf && (!answers() || g_in - DEC->in_rd > PL_DEC_IN_SIZE - COPY))
        return;
    for (uint32_t i = 0; i < g_n && room; i++) {
        const struct block *b = &g_b[i];
        const uint8_t *p = plat_ram(b->pa, b->n);

        while (room && g_in < b->end) {     // blocks are whole 16-bit words, so g_in is even
            uint32_t at = b->n - (b->end - g_in), w = (uint32_t)p[at + 1u] | (uint32_t)p[at] << 8;
            volatile uint16_t *to = (volatile uint16_t *)ring + (g_in % PL_DEC_IN_SIZE) / 2u;

            *to = (uint16_t)w;
            g_in += 2u;
            room -= 2u;
        }
        if (b->last) {
            if (g_in >= b->end)
                end = g_in + 1u;
            break;
        }
    }
    __sync_synchronize();
    DEC->in_wr = g_in;
    __sync_synchronize();
    if (end > g_in)
        DEC->in_end = 1;
}

int music_step(int32_t (*mix)[2], uint32_t frames)
{
    volatile uint32_t *ring = g_dec + (PL_DEC_PCM - PL_DEC_BASE) / 4u;
    uint32_t n;

    if (!g_on)
        return 0;
    if ((g_speech ? g_hold || g_sent == g_frames : !g_n) || DEC->in_rd + DEC->pcm_wr + g_frames != g_seen) {
        g_seen = DEC->in_rd + DEC->pcm_wr + g_frames;
        g_moved = g_now;
    }
    if (!g_deaf && g_now - g_moved > (answers() ? STUCK : DEAF)) {
        mlog("music: nothing from n6230idec, playing silence");
        if (!g_speech)
            g_since = g_now - (uint64_t)heard() * HZ / SILENT_BPS;
        g_silent = g_now - (uint64_t)g_frames * HZ / 48000u;
        g_deaf = 1;
    }
    if (g_speech) {
        if (g_hold)
            return 1;
        if (g_deaf) {
            n = g_sent - g_frames;
            g_frames += n < frames ? n : frames;
            return 1;
        }
    } else
        feed();
    if (g_deaf || !answers())
        return 1;
    n = DEC->pcm_wr - g_frames;
    __sync_synchronize();
    if (n > frames)
        n = frames;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t w = ring[(g_frames + i) % PL_DEC_PCM_FRAMES];

        mix[i][0] += (int32_t)(int16_t)w * (int32_t)g_gain >> 12;
        mix[i][1] += ((int32_t)w >> 16) * (int32_t)g_gain >> 12;
    }
    g_frames += n;
    __sync_synchronize();
    DEC->pcm_rd = g_frames;
    return 1;
}

void music_reset(void)
{
    uint32_t a, b;

    music_stop(&a, &b);
}
