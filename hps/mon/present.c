// SPDX-License-Identifier: GPL-3.0-or-later
// The phone's screen to the core: a finished picture is copied to the next of four slots in DDR, then published in one
// word (PL_CORE_PUB), which also carries the phone's vibration. The scaler may show a slot for 50 ms after that; with a
// picture every 1/60 s at the most, a slot is written again only after 66.
#include "mon.h"

#define PUB     ((volatile uint32_t *)MON_VA_OF(PL_CORE_PUB))
#define QUIET   (HZ / 500u)             // the phone has stopped drawing for 2 ms: the picture is whole
#define LATE    (HZ / 50u)              // or it keeps drawing: at least one every 20 ms
#define APART   (HZ / 60u)              // but never closer than this
#define DIM     13u                     // of 32: without its light the screen is dark, but can still be read

static uint32_t g_shown, g_slot;        // g_lcd_changes as last published
static uint32_t g_picture, g_vibra;     // what PUB holds
static uint32_t g_frames;               // of sound, since the start
static uint64_t g_since;                // when the first change since then was seen
static uint64_t g_next;                 // no picture before this

static void publish(uint32_t picture, uint32_t vibra)
{
    g_picture = picture;
    g_vibra = vibra;
    dsb();
    *PUB = picture | vibra << PL_PUB_VIBRA;
}

void present_reset(void)
{
    publish(0, 0);
    *(volatile uint32_t *)MON_VA_OF(PL_AUD_WR) = 0;
    dsb();
    g_frames = 0;
    g_shown = g_lcd_changes - 1u;
    g_slot = 0;
    g_since = g_next = 0;
}

// The sound: into the core's ring, and the count after the frames it counts
void plat_audio(const int16_t *s, uint32_t n)
{
    volatile uint32_t *ring = (volatile uint32_t *)MON_VA_OF(PL_AUD_RING);

    for (; n; n--, s += 2)
        ring[g_frames++ % PL_AUD_FRAMES] = (uint16_t)s[0] | (uint32_t)(uint16_t)s[1] << 16;
    dsb();
    *(volatile uint32_t *)MON_VA_OF(PL_AUD_WR) = g_frames;
}

// two RGB565 pixels at level / 32: every other colour at once, so that each has room above it
static uint32_t dimmed(uint32_t two, uint32_t level)
{
    return ((two & 0x07E0F81Fu) * level >> 5 & 0x07E0F81Fu) | ((two >> 5 & 0x07C0F83Fu) * level & 0xF81F07E0u);
}

void present_tick(void)
{
    volatile uint32_t *d;
    uint32_t level;

    if (uem_vibra() != g_vibra)
        publish(g_picture, uem_vibra());
    if (g_lcd_changes == g_shown) {
        g_since = 0;
        return;
    }
    if (!g_since)
        g_since = g_now;
    if ((g_now - g_lcd_at < QUIET && g_now - g_since < LATE) || g_now < g_next)
        return;
    g_shown = g_lcd_changes;
    g_since = 0;
    if (!lcd_lit()) {
        publish(0, g_vibra);
        return;
    }
    g_next = g_now + APART;
    g_slot = (g_slot + 1u) % PL_PRESENT_SLOTS;
    d = (volatile uint32_t *)MON_VA_OF(PL_PRESENT_BASE + g_slot * PL_PRESENT_STRIDE);
    level = DIM + (32u - DIM) * uem_light() / 0xFFu;
    for (uint32_t y = 0; y < PL_FB_H; y++) {
        const uint32_t *s = (const uint32_t *)&g_lcd[y * LCD_SIDE];

        for (uint32_t x = 0; x < PL_FB_W; x += 2, s++)
            *d++ = dimmed(lcd_line(y) ? *s : 0xFFFFFFFFu, level);
    }
    publish(PL_PUB_VALID | g_slot, g_vibra);
}
