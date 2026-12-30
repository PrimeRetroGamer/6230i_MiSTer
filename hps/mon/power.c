// SPDX-License-Identifier: GPL-3.0-or-later
// The power chip on the CBUS: device 1 (UEM: clock, watchdog, power key, voltages), 2, and 4 (the battery gauge).
#include "regs.h"
#include "../common/n6230i_platform.h"

// the UEM's registers. The alarm's hour and minute; with SET_CLOCK in the hour they set the clock instead
enum { UEM_ID, UEM_DAYS, UEM_MINUTE, UEM_HOUR, UEM_ALARM, UEM_EVENTS_HIGH, UEM_MASK_HIGH, UEM_SECONDS = 0x11,
       UEM_MINUTES = 0x12, UEM_WATCHDOG = 0x12, UEM_HOURS = 0x13, UEM_EVENTS = 0x15, UEM_MASK = 0x16,
       UEM_MEASURE = 0x19, UEM_MEASURED = 0x1A, UEM_LINES = 0x1F };
enum { EVENT_SECOND = 1, EVENT_MINUTE = 2, EVENT_DAY = 4, EVENT_ALARM = 8, EVENT_POWER_KEY = 0x200 };
#define LIGHT       0x09u               // device 2: the display's light, 0 full to 0xFF off; the phone fades it itself
// device 1, written (read, it is the seconds): the vibrating motor. Bits 7:4: the pulse's width in sixteenths, less one
#define VIBRA       0x11u
#define VIBRA_ON    0x08u
#define VIBRA_FULL  0x04u               // no pulses: on all the time
#define SET_CLOCK   0x80u
#define MEASURE     0x800u

static struct {
    uint16_t r1[32], r2[32], gauge[32];
    uint32_t raw, adc, wd;
    uint32_t clock;                     // seconds, days included; it runs on a cell of its own while the phone is off
    uint64_t second;                    // when it counts the next one
    uint64_t kick, key_until;
    int key;
} g_uem;

uint32_t uem_reg(unsigned n) { return g_uem.r1[n]; }
uint32_t uem_light(void) { return 0xFFu - (g_uem.r2[LIGHT] & 0xFFu); }

uint32_t uem_vibra(void)
{
    uint32_t v = g_uem.r1[VIBRA];

    return !(v & VIBRA_ON) ? 0 : v & VIBRA_FULL ? 0xFFu : (v & 0xF0u) + 0xFu;
}

static uint32_t uem_shown(void) { return g_uem.raw & ~(g_uem.r1[UEM_MASK] | (uint32_t)g_uem.r1[UEM_MASK_HIGH] << 16); }

void uem_line(void)                     // a level: the handler clears the chip's bits, never the CTSI source
{
    ctsi_level(2, 15, uem_shown() != 0);
}

#define DAY_S   86400u

uint32_t uem_clock(void) { return g_uem.clock; }
uint32_t uem_clock_regs(void)
{
    return g_uem.r1[UEM_MINUTE] | (uint32_t)g_uem.r1[UEM_HOUR] << 8 | (uint32_t)g_uem.r1[UEM_ALARM] << 16;
}

static void uem_second(void)
{
    uint32_t h = g_uem.r1[UEM_HOUR] & 0x1Fu, m = g_uem.r1[UEM_MINUTE] & 0x3Fu;
    uint32_t at = h < 24u && m < 60u ? h * 3600u + m * 60u : DAY_S;
    uint32_t s = (g_uem.clock + 1u) % CLOCK_PERIOD;

    g_uem.second += HZ;
    if (g_uem.r1[UEM_HOUR] & SET_CLOCK) {
        g_uem.r1[UEM_HOUR] &= (uint16_t)~SET_CLOCK;
        if (at < DAY_S)
            s = s - s % DAY_S + at;
        g_uem.raw |= EVENT_SECOND;
    } else {
        g_uem.raw |= EVENT_SECOND | (s % 60u ? 0u : EVENT_MINUTE) | (s % DAY_S ? 0u : EVENT_DAY) |
                     (s % DAY_S == at ? EVENT_ALARM : 0u);
    }
    g_uem.clock = s;
    uem_line();
}

void uem_run(void)
{
    while (g_now >= g_uem.second)
        uem_second();
    if (g_now >= g_uem.key_until) {
        g_uem.key_until = NEVER;
        g_uem.raw |= EVENT_POWER_KEY;            // the firmware learns of the release from an event
        uem_line();
    }
    if (g_uem.wd && g_now >= g_uem.kick + (uint64_t)g_uem.wd * HZ) {
        g_uem.wd = 0;
        dev_stop(STOP_OFF, "the power chip's watchdog ran out: the phone switches off");
    }
}

uint64_t uem_next(void)
{
    uint64_t w = g_uem.wd ? g_uem.kick + (uint64_t)g_uem.wd * HZ : NEVER;

    return least(g_uem.second, least(w, g_uem.key_until));
}

static uint32_t uem_read(unsigned reg)
{
    uint32_t s = g_uem.clock;

    switch (reg) {
    case UEM_ID: return 0x0190;
    case UEM_DAYS: return s / DAY_S;
    case UEM_EVENTS_HIGH: return uem_shown() >> 16;
    case UEM_SECONDS: return s % 60u | 0x80u;
    case UEM_MINUTES: return s / 60u % 60u;
    case UEM_HOURS: return s / 3600u % 24u;
    case UEM_EVENTS: return uem_shown() & 0xFFFFu;
    case UEM_MEASURED: return g_uem.adc;
    case 0x07: case 0x1B: case 0x1C: case 0x1D: case 0x1E: return 0;
    case UEM_LINES: return 0x0800u | (g_uem.key || g_uem.key_until < NEVER ? 2u : 0u) | 4u;     // 4: a SIM is in
    default:   return g_uem.r1[reg];
    }
}

static void uem_write(unsigned reg, uint32_t v)
{
    static const struct { uint8_t ch; uint16_t v; } adc[] = { { 6, 0x1B6 }, { 1, 0x147 }, { 12, 0x248 }, { 5, 0x3FF } };

    v &= 0xFFFFu;
    if (reg == UEM_DAYS) {
        g_uem.clock = (v & 0xFFu) * DAY_S + g_uem.clock % DAY_S;
    } else if (reg == UEM_EVENTS_HIGH) {
        g_uem.raw &= ~((v & 0xFFu) << 16);
    } else if (reg == UEM_EVENTS) {
        g_uem.raw &= ~v;
    } else if (reg == UEM_WATCHDOG) {
        g_uem.kick = g_now;
        g_uem.wd = v & 0x3Fu;
        if (!g_uem.wd)
            dev_stop(STOP_OFF, "the phone switched itself off");
    } else if (reg == UEM_MEASURE && (v & MEASURE)) {
        g_uem.adc = 0x180;
        for (unsigned i = 0; i < sizeof adc / sizeof adc[0]; i++)
            if (adc[i].ch == (v >> 12 & 0xFu))
                g_uem.adc = adc[i].v;
        v &= ~(MEASURE | 0x40u);
    }
    g_uem.r1[reg] = (uint16_t)v;
    if (reg == UEM_EVENTS_HIGH || reg == UEM_MASK_HIGH || reg == UEM_EVENTS || reg == UEM_MASK)
        uem_line();
}

uint32_t cbus_read(unsigned dev, unsigned reg)
{
    return dev == 1 ? uem_read(reg) : dev == 2 ? g_uem.r2[reg] : dev == 4 ? g_uem.gauge[reg] : 0u;
}

void cbus_write(unsigned dev, unsigned reg, uint32_t v)
{
    if (dev == 1) {
        uem_write(reg, v);
    } else if (dev == 2) {
        if (reg == 0x17)                // the trim comparator: bit 15 answers a six-bit trial
            v = (v & 0x7FFFu) | ((v & 0x40u) && (v >> 7 & 0x3Fu) >= 32u ? 0x8000u : 0u);
        g_uem.r2[reg] = (uint16_t)v;
        if (reg == LIGHT)
            lcd_touch();
    } else if (dev == 4 && reg != 0 && reg != 0x0E && reg != 0x0F && reg != 0x15) {
        g_uem.gauge[reg] = (uint16_t)v; // the rest reads as if no current flowed
    }
}

void power_key(int down)
{
    if (down == g_uem.key)
        return;
    g_uem.key = down;
    if (g_uem.key_until < NEVER)        // still the press that switched the phone on: its own event is to come
        return;
    g_uem.raw |= EVENT_POWER_KEY;
    uem_line();
}

void uem_init(uint32_t clock, uint32_t clock_regs)
{
    for (unsigned k = 0; k < 32; k++)
        g_uem.r1[k] = g_uem.r2[k] = g_uem.gauge[k] = 0;
    g_uem.r1[UEM_MASK] = 0xFFFF;
    g_uem.r1[UEM_MASK_HIGH] = 0xFF;
    g_uem.r1[UEM_MINUTE] = clock_regs & 0xFFu;
    g_uem.r1[UEM_HOUR] = clock_regs >> 8 & 0xFFu;
    g_uem.r1[UEM_ALARM] = clock_regs >> 16 & 0xFFu;
    g_uem.gauge[0x0E] = 0x7FFF;
    g_uem.gauge[0x0F] = 1638;
    g_uem.gauge[0x15] = 819;
    g_uem.raw = g_uem.adc = g_uem.wd = 0;
    g_uem.kick = 0;
    g_uem.key = 0;
    g_uem.clock = clock % CLOCK_PERIOD;
    g_uem.second = HZ;
    g_uem.key_until = HZ * 3ull / 2u;   // the phone starts inside the press that switched it on
}
