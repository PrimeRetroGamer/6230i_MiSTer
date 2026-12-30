// SPDX-License-Identifier: GPL-3.0-or-later
// The sound DSP's video player: the pictures of a 3GP clip. dsp.c hands it the phone's blocks and asks it for pictures;
// they are decoded by n6230idec on Linux (../dec, n6230i_dec.h).
#include "dev.h"
#include "../common/n6230i_platform.h"
#include "../common/n6230i_dec.h"

#define VID         ((volatile struct n6230ivid *)(g_dec + N6230IVID_AT / 4u))
#define STUCK       (2u * HZ)           // no picture for this long, with one asked for

static int g_on;
static uint32_t g_in, g_out;            // blocks passed on; pictures taken
static struct picture g_last;
static uint64_t g_asked;                // when the picture now asked for was first asked for; 0: none is

static int answers(void)                // 1: the decoder's words are about this clip
{
    int yes = VID->ack == VID->gen;

    __sync_synchronize();
    return yes;
}

void video_start(uint32_t codec, uint32_t w, uint32_t h)
{
    if (!w || (w & 1u) || w > N6230IVID_W_MAX || !h || h > N6230IVID_H_MAX) {
        if (codec != N6230IVID_NONE)
            mlog("video: no pictures of %u x %u", w, h);
        codec = N6230IVID_NONE;
    }
    VID->codec = codec;
    VID->w = w;
    VID->h = h;
    VID->in_wr = VID->out_rd = 0;
    __sync_synchronize();
    VID->gen = VID->gen + 1u;
    g_in = g_out = 0;
    g_asked = 0;
    g_on = codec != N6230IVID_NONE;
}

void video_contrast(uint32_t level) { VID->contrast = level; }

void video_stop(void)
{
    if (g_on)
        video_start(N6230IVID_NONE, 0, 0);
}

// While the clip is paused no blocks come, so a picture asked for may be long in coming
void video_paused(void) { g_asked = 0; }

int video_room(void) { return g_on && answers() && g_in - VID->in_rd < PL_DEC_VIN_SLOTS; }

void video_block(const uint8_t *p)
{
    volatile uint32_t *to = g_dec + (PL_DEC_VIN - PL_DEC_BASE + g_in % PL_DEC_VIN_SLOTS * PL_DEC_VIN_SLOT) / 4u;

    if (!video_room())
        return;
    for (uint32_t i = 0; i < N6230IVID_BLOCK; i += 4u)
        *to++ = le32(p + i);
    __sync_synchronize();
    VID->in_wr = ++g_in;
}

// At the clip's end the last picture is given once more, marked as the last. pa 0: it is taken, but not wanted.
int video_picture(uint32_t pa, struct picture *p)
{
    uint32_t slot, bytes, *to;
    volatile uint32_t *from;
    int done;

    if (!g_on)
        return -1;
    if (!g_asked)
        g_asked = g_now;
    if (!answers())
        return g_now - g_asked > STUCK ? -1 : 0;
    done = (int)VID->done;
    __sync_synchronize();
    if (VID->out_wr == g_out) {
        if (!done || !g_out)
            return done || g_now - g_asked > STUCK ? -1 : 0;
        slot = (g_out - 1u) % PL_DEC_VOUT_SLOTS;        // the decoder has stopped, so it is still there
        g_last.last = 1;
    } else {
        __sync_synchronize();
        slot = g_out % PL_DEC_VOUT_SLOTS;
        g_last = (struct picture){ VID->pic[slot].number, VID->pic[slot].w, VID->pic[slot].h, 0 };
    }
    bytes = g_last.w * g_last.h * 2u;
    if (pa) {
        to = bytes && !(pa & 3u) && bytes <= PL_DEC_VOUT_SLOT ? (uint32_t *)plat_ram(pa, bytes) : 0;
        if (!to)
            return -1;
        from = g_dec + (PL_DEC_VOUT - PL_DEC_BASE + slot * PL_DEC_VOUT_SLOT) / 4u;
        for (uint32_t i = 0; i < bytes / 4u; i++)
            to[i] = from[i];
    }
    if (!g_last.last) {
        __sync_synchronize();
        VID->out_rd = ++g_out;
    }
    g_asked = 0;
    *p = g_last;
    return 1;
}
