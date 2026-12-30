// SPDX-License-Identifier: GPL-3.0-or-later
// The devices of the 6230i's chip, TIKUEDGE v1.11, as far as firmware 03.89 uses them. Register names, addresses and
// most behaviour come from the ngfxe project's documentation (https://github.com/defteame/ngfxe); the code is our own.
// A register without behaviour keeps what is written to it (g_regs).
#include "regs.h"
#include "../common/n6230i_platform.h"

#define TC_PA       0x08000000u

uint64_t g_now;

static unsigned g_stop;
static int g_sleep;
static int g_moved;                     // a register changed: deadlines are worked out again
static uint64_t g_next;

void dev_stop(unsigned why, const char *text)
{
    if (!g_stop) {
        g_stop = why;
        mlog("%s", text);
    }
}

// ---------------------------------------------------------------- ICV (IRQ) and FICV (FIQ)
// Six banks of 32, 0x40 apart

struct icv {
    uint32_t mask[6], req[6], line[6], nest[6];
    uint32_t follow;                    // bank 0's requests that follow their line instead of latching
};
static struct icv g_icv, g_ficv;

static void icv_line(struct icv *c, unsigned bank, unsigned bit, int on)
{
    uint32_t m = 1u << bit;

    if (on) {
        c->line[bank] |= m;
        c->req[bank] |= m;
    } else {
        c->line[bank] &= ~m;
        if (bank == 0 && (c->follow & m))
            c->req[0] &= ~m;
    }
}

static int icv_active(const struct icv *c)
{
    return c->nest[0] == 0 &&
           ((c->req[0] & c->mask[0]) | (c->req[1] & c->mask[1]) | (c->req[2] & c->mask[2]) |
            (c->req[3] & c->mask[3]) | (c->req[4] & c->mask[4]) | (c->req[5] & c->mask[5])) != 0;
}

static uint32_t icv_read(const struct icv *c, uint32_t off)
{
    unsigned k = off >> 6;

    if (k > 5)
        return 0;
    switch (off & 0x3Cu) {
    case 0x04: return c->mask[k];
    case 0x10: return c->req[k] & c->mask[k];
    case 0x14: return c->req[k];
    case 0x1C: return c->line[k];
    case 0x28: return c->nest[k];
    default:   return 0;
    }
}

static void icv_write(struct icv *c, uint32_t off, uint32_t v)
{
    unsigned k = off >> 6;

    if (k > 5)
        return;
    switch (off & 0x3Cu) {
    case 0x04: c->mask[k] = v; break;
    case 0x08: c->mask[k] |= v; break;
    case 0x0C: c->mask[k] &= ~v; break;
    case 0x10: c->req[k] &= ~v | (k == 0 ? c->follow & c->line[0] : 0u); break;
    case 0x20: c->nest[k]++; break;
    case 0x24: if (c->nest[k]) c->nest[k]--; break;
    case 0x28: c->nest[k] = v; break;   // the scheduler starts, and an IRQ handler ends, by writing 0
    default: break;
    }
}

// ---------------------------------------------------------------- CTSI: the 2G side's interrupts and system timer
// Nine 16-bit banks: 0-1 go to FICV bank 0 bit 27, 2-8 to ICV bank 0 bit 26. The timer MTCR counts edges of the 32,768
// Hz clock / (MTPLR + 1); a match with MTITR raises bank 2 bit 7. The call timer (word at 0x10E, 10 ms as the firmware
// sets it) raises bank 2 bit 0 while it is enabled; the card driver counts its power-off pause in these.

static const uint16_t IMSR[9] = { 0x08, 0x0C, 0x10, 0x14, 0x18, 0x1C, 0x20, 0x154, 0x158 };
static const uint16_t IIDR[9] = { 0xB8, 0xBA, 0x100, 0x102, 0x104, 0x106, 0x108, 0x126, 0x128 };
#define IRQ_NEST    0x24u               // written; read 2 above
#define FIQ_NEST    0x28u
#define SCC_HIGH    0x38u               // the sleep clock's count, 16 bits and 4
#define SCC_LOW     0x3Au
#define CT_ENABLE   0x30u               // bit 11: the call timer
#define SOFT_IRQS   0x7800u             // bank 2: always pending, taken by unmasking
#define CALL_TIMER  0x10Eu
#define MTDIV       0x112u              // the divider's own count
#define MTPLR       0x114u
#define MTCR        0x116u
#define MTITR       0x118u

static struct {
    uint16_t mask[9], pend[9];
    uint32_t irq_nest, fiq_nest;
    uint16_t dsp_mask[0x140 / 4];
    uint64_t mt0, next;                 // the slow-clock edge at which MTCR was 0; the next match
    uint64_t call;                      // the call timer's next interrupt
} g_ct;

static void kbd_ack(void);

static uint64_t edges(void) { return g_now * 256u / 203125u; }      // 32768 / 26000000

static uint64_t mtcr(void) { return (edges() - g_ct.mt0) / (get16(R_CTSI + MTPLR) + 1u); }

static void ctsi_arm(void)
{
    uint32_t per = get16(R_CTSI + MTPLR) + 1u, d;
    uint64_t c = mtcr();

    d = (get16(R_CTSI + MTITR) - (uint32_t)c) & 0xFFFFu;
    if (!d)
        d = 0x10000u;
    g_ct.next = ((g_ct.mt0 + (c + d) * per) * 203125u + 255u) / 256u;
}

static uint32_t call_period(void)       // (word + 1) x the system type's prescaler, in 13 MHz clocks
{
    uint32_t type = get16(R_CTSI + 0x02);
    uint32_t pre = type & 0x40u ? 12u : type & 0x20u ? 9u : type & 0x10u ? 16u : type & 0x08u ? 8u : 12u;

    return (get16(R_CTSI + CALL_TIMER) + 1u) * pre * 2u;
}

static void ctsi_lines(void)
{
    uint32_t irq = 0, fiq = 0;
    unsigned k;

    for (k = 0; k < 2; k++)
        fiq |= g_ct.pend[k] & ~(uint32_t)g_ct.mask[k];
    for (; k < 9; k++)
        irq |= g_ct.pend[k] & ~(uint32_t)g_ct.mask[k];
    icv_line(&g_icv, 0, 26, irq && !g_ct.irq_nest);
    icv_line(&g_ficv, 0, 27, fiq && !g_ct.fiq_nest);
}

void ctsi_raise(unsigned bank, unsigned bit)
{
    g_ct.pend[bank] |= (uint16_t)(1u << bit);
    ctsi_lines();
}

void ctsi_level(unsigned bank, unsigned bit, int on)
{
    g_ct.pend[bank] = (uint16_t)((g_ct.pend[bank] & ~(1u << bit)) | (on ? 1u << bit : 0u));
    ctsi_lines();
}

int ctsi_masked(unsigned bank, unsigned bit) { return g_ct.mask[bank] >> bit & 1; }

static int ctsi_pair(uint32_t off)      // registers with a set address and a clear address two on
{
    return off == 0x02 || off == 0x2C || off == 0x30 || off == 0x34 || off == 0x4A || off == 0x4E || off == 0x6E;
}

static int ctsi_dspmask(uint32_t off) { return (off >= 0x52 && off < 0x6E) || (off >= 0x15C && off < 0x188); }

static uint32_t ctsi_read(uint32_t off, unsigned size)
{
    unsigned k;

    if (size == 4)
        return ctsi_read(off, 2) | ctsi_read(off + 2, 2) << 16;
    if (off == MTDIV) {
        uint32_t per = get16(R_CTSI + MTPLR);

        return per - (uint32_t)((edges() - g_ct.mt0) % (per + 1u));
    }
    if (off == MTCR)
        return (uint32_t)mtcr() & 0xFFFFu;
    for (k = 0; k < 9; k++) {
        if (off == IMSR[k])
            return g_ct.mask[k];
        if (off == IMSR[k] + 2u)
            return ~(uint32_t)g_ct.mask[k] & 0xFFFFu;
        if (off == IIDR[k])
            return g_ct.pend[k];
    }
    if (off == 0)
        return get16(R_CTSI) & ~0x0200u;
    if (off == IRQ_NEST + 2u)
        return g_ct.irq_nest;
    if (off == FIQ_NEST + 2u)
        return g_ct.fiq_nest;
    if (off == SCC_HIGH || off == SCC_LOW) {
        uint32_t scc = (uint32_t)edges() & 0xFFFFFu;

        return off == SCC_HIGH ? scc >> 4 : scc & 0xFu;
    }
    if (off >= 2 && ctsi_pair(off - 2))
        return get16(R_CTSI + off - 2);
    if (ctsi_dspmask(off))
        return g_ct.dsp_mask[(off - 0x52) >> 2] ^ ((off - 0x52) & 2 ? 0xFFFFu : 0u);
    return rd(g_regs + R_CTSI + off, size);
}

static uint32_t nest_step(uint32_t n, uint32_t v)
{
    return v == 0x10 ? n + 1 : v == 0x08 ? (n ? n - 1 : 0) : v == 0x04 ? 0 : n;
}

static void ctsi_write(uint32_t off, unsigned size, uint32_t v)
{
    unsigned k;

    if (size == 4) {
        ctsi_write(off, 2, v & 0xFFFFu);
        ctsi_write(off + 2, 2, v >> 16);
        return;
    }
    v &= 0xFFFFu;
    for (k = 0; k < 9; k++) {
        if (off == IMSR[k] || off == IMSR[k] + 2u) {
            g_ct.mask[k] = (uint16_t)(off == IMSR[k] ? g_ct.mask[k] | v : g_ct.mask[k] & ~v);
            ctsi_lines();
            return;
        }
        if (off == IIDR[k]) {
            g_ct.pend[k] &= (uint16_t)~v;
            if (k == 2) {
                g_ct.pend[2] |= SOFT_IRQS;
                if (v & 4u)
                    kbd_ack();
                uem_line();             // the power chip's is a level
                return;
            }
            if (k == 0 && sim_status())
                g_ct.pend[0] |= 4u;     // so is the SIM reader's
            ctsi_lines();
            return;
        }
    }
    if (off == IRQ_NEST || off == FIQ_NEST) {
        if (off == IRQ_NEST)
            g_ct.irq_nest = nest_step(g_ct.irq_nest, v);
        else
            g_ct.fiq_nest = nest_step(g_ct.fiq_nest, v);
        ctsi_lines();
        return;
    }
    if (off == 0 && (v & 0x000Cu))
        dev_stop(STOP_RESET, "the phone asked for a reset");
    if (ctsi_pair(off)) {
        v |= get16(R_CTSI + off);
    } else if (off >= 2 && ctsi_pair(off - 2)) {
        off -= 2;
        v = get16(R_CTSI + off) & ~v;
    } else if (ctsi_dspmask(off)) {
        uint16_t *m = &g_ct.dsp_mask[(off - 0x52) >> 2];

        *m = (uint16_t)((off - 0x52) & 2 ? *m & ~v : *m | v);
        return;
    }
    set16(R_CTSI + (off & ~1u), v);
    if (off == MTPLR)                   // a new divider starts a new count
        g_ct.mt0 = edges();
    if (off == MTPLR || off == MTITR)
        ctsi_arm();
    if (off == CT_ENABLE) {
        if (!(v & 0x0800u))
            g_ct.call = NEVER;
        else if (g_ct.call == NEVER)
            g_ct.call = g_now + call_period();
    }
}

// ---------------------------------------------------------------- timers
// Timer0-4 (20.58 MHz) and RTC0-1 (32,768 Hz): MODE, PRESCALER, COUNT, DELTA. They count down and on below zero: the
// phone takes a negative count for "overdue". Timer4 interrupts (ICV bank 0 bit 7) for as long as it runs at or below
// zero.

enum { TM_MODE = 0x04, TM_PRESCALER = 0x0C, TM_COUNT = 0x10, TM_DELTA = 0x14 };

struct counter {
    uint32_t mode, pre, at;
    uint64_t epoch, next;
};
static struct counter g_tm[7];          // 0-4 the timers, 5-6 the RTCs

static uint64_t tm_ticks(const struct counter *t)
{
    uint64_t d = g_now - t->epoch;

    d = t < g_tm + 5 ? d * 19u / 24u : d * 256u / 203125u;
    return t->pre ? d / (t->pre + 1u) : d;
}

static uint32_t tm_count(const struct counter *t)
{
    return t->mode & 1u ? t->at - (uint32_t)tm_ticks(t) : t->at;
}

static void tm_arm(struct counter *t)
{
    int32_t left = (int32_t)tm_count(t);

    if (t != g_tm + 4)
        return;
    icv_line(&g_icv, 0, 7, 0);
    if (!(t->mode & 1u))
        t->next = NEVER;
    else if (left <= 0)
        t->next = g_now;
    else
        t->next = t->epoch + ((tm_ticks(t) + (uint32_t)left) * (t->pre + 1u) * 24u + 18u) / 19u;
}

static void tm_rebase(struct counter *t, uint32_t c)
{
    t->at = c;
    t->epoch = g_now;
    tm_arm(t);
}

static uint32_t tm_read(struct counter *t, uint32_t off)
{
    uint32_t v = 0;

    switch (off & ~3u) {
    case TM_MODE: v = t->mode; break;
    case TM_PRESCALER: v = t->pre; break;
    case TM_COUNT: v = tm_count(t); break;
    default: break;
    }
    return v >> 8 * (off & 3u);
}

static void tm_write(struct counter *t, uint32_t off, uint32_t v)
{
    uint32_t c = tm_count(t);

    switch (off) {
    case TM_MODE: t->mode = v; tm_rebase(t, c); return;
    case TM_PRESCALER: t->pre = v & 0xFFFu; tm_rebase(t, c); return;
    case TM_COUNT: tm_rebase(t, v); return;
    case TM_DELTA: t->at += v; tm_arm(t); return;
    default: return;
    }
}

static void tm_run(void)
{
    if (g_now >= g_tm[4].next) {
        icv_line(&g_icv, 0, 7, 1);
        g_tm[4].next = NEVER;
    }
}

// ---------------------------------------------------------------- UIF: the keypad's two ports and the CBUS master

// the matrix: port 0 lines 0-3 are its columns, port 1 lines 0-4 its rows; the rest ground a line of their own
#define KEY(c, r)       (uint8_t)((c) << 4 | (r))
#define DIRECT(p, bit)  (uint8_t)(0x80 | (p) << 4 | (bit))
static const uint8_t KEYS[N6230IK_COUNT] = {
    [N6230IK_UP] = DIRECT(0, 4), [N6230IK_DOWN] = DIRECT(0, 5), [N6230IK_SELECT] = DIRECT(1, 5),
    [N6230IK_LEFT] = KEY(0, 4), [N6230IK_RIGHT] = KEY(3, 4), [N6230IK_LSOFT] = KEY(0, 3), [N6230IK_RSOFT] = KEY(3, 3),
    [N6230IK_CALL] = KEY(1, 3), [N6230IK_END] = KEY(2, 3), [N6230IK_STAR] = KEY(3, 2), [N6230IK_HASH] = KEY(3, 0),
    [N6230IK_DIGIT(0)] = KEY(3, 1), [N6230IK_DIGIT(1)] = KEY(0, 2), [N6230IK_DIGIT(2)] = KEY(0, 1),
    [N6230IK_DIGIT(3)] = KEY(0, 0), [N6230IK_DIGIT(4)] = KEY(1, 2), [N6230IK_DIGIT(5)] = KEY(1, 1),
    [N6230IK_DIGIT(6)] = KEY(1, 0), [N6230IK_DIGIT(7)] = KEY(2, 2), [N6230IK_DIGIT(8)] = KEY(2, 1),
    [N6230IK_DIGIT(9)] = KEY(2, 0), [N6230IK_VOLUP] = KEY(1, 4), [N6230IK_VOLDOWN] = KEY(2, 4),
};
#define ACK_LINES 0x3Fu                 // what the interrupt's acknowledge clears of the edge latches

static struct {
    uint32_t held;
    uint8_t level[2], isr[2], seen[2];
    int op;                             // CBUS transfer under way: 0x400 | the control register's bits
} g_kb;

static uint32_t port_levels(unsigned p)
{
    uint32_t base = R_UIF + 0xCu * p, other = R_UIF + 0xCu * !p;
    uint32_t ddr = get16(base + 2), low = 0, driven_low = get16(other + 2) & ~get16(other), k;

    for (k = 0; k < N6230IK_POWER; k++) {
        uint8_t w = KEYS[k];

        if (!(g_kb.held >> k & 1u))
            continue;
        if (w & 0x80u) {
            if ((w >> 4 & 1u) == p)
                low |= 1u << (w & 7u);
        } else if (driven_low >> (p ? w >> 4 : w & 0xFu) & 1u) {
            low |= 1u << (p ? w & 0xFu : w >> 4);
        }
    }
    return ((get16(base) & ddr) | (~ddr & ~low)) & 0xFFu;       // inputs are pulled up
}

static void kbd_eval(void)
{
    int raise = 0;

    for (unsigned p = 0; p < 2; p++) {
        uint32_t base = R_UIF + 0xCu * p, now = port_levels(p), was = g_kb.level[p], ier = get16(base + 8), cur;

        // falling edges latch where IER is clear, rising ones where it is set; on inputs only
        g_kb.isr[p] |= (uint8_t)(((was & ~now & ~ier) | (~was & now & ier)) & ~get16(base + 2));
        g_kb.level[p] = (uint8_t)now;
        cur = g_kb.isr[p] & get16(base + 4);
        raise |= (cur & ~(uint32_t)g_kb.seen[p]) != 0;
        g_kb.seen[p] = (uint8_t)cur;
    }
    if (raise)
        ctsi_raise(2, 2);
}

static void kbd_ack(void)
{
    for (unsigned p = 0; p < 2; p++) {
        g_kb.isr[p] &= (uint8_t)~ACK_LINES;
        g_kb.seen[p] = (uint8_t)(g_kb.isr[p] & get16(R_UIF + 0xCu * p + 4));
    }
}

void dev_keys(uint32_t keys)
{
    if (keys == g_kb.held)
        return;
    g_kb.held = keys;
    power_key(keys >> N6230IK_POWER & 1u);
    kbd_eval();
    g_moved = 1;
}

// The firmware writes the start bit before the data, so a transfer is made on the next access to the port, not at the
// start
static void cbus_finish(void)
{
    uint32_t op = (uint32_t)g_kb.op, v;

    if (!op)
        return;
    g_kb.op = 0;
    if (op & 0x200u) {
        cbus_write(op >> 5 & 7u, op & 0x1Fu, get16(R_UIF + 0x24) << 16 | get16(R_UIF + 0x26));
    } else {
        v = cbus_read(op >> 5 & 7u, op & 0x1Fu);
        set16(R_UIF + 0x26, v);
        set16(R_UIF + 0x24, v >> 16);
    }
}

static uint32_t uif_read(uint32_t off, unsigned size)
{
    cbus_finish();
    switch (off) {
    case 0x00: return port_levels(0);
    case 0x0C: return port_levels(1);
    case 0x06: return g_kb.isr[0];
    case 0x12: return g_kb.isr[1];
    case 0x22: return get16(R_UIF + 0x22) | 0x400u;
    default:   return rd(g_regs + R_UIF + off, size);
    }
}

static void uif_write(uint32_t off, unsigned size, uint32_t v)
{
    if (off == 0x20 || off == 0x22)
        cbus_finish();
    switch (off) {
    case 0x02: case 0x04: case 0x08: case 0x0A: case 0x0E: case 0x10: case 0x14: case 0x16:
        v = (get16(R_UIF + off) | (v & 0xFFu)) & ~(v >> 8) & 0xFFu;     // the low byte sets, the high byte clears
        break;
    case 0x06: case 0x12:              // a written 1 acknowledges the line
        g_kb.isr[off == 0x12] &= (uint8_t)~v;
        kbd_eval();
        return;
    case 0x2A:
        return;
    default:
        break;
    }
    wr(g_regs + R_UIF + off, size, v);
    if (off < 0x18)
        kbd_eval();
    else if (off == 0x22 && (v & 0x300u))
        g_kb.op = (int)(0x400u | (v & 0x3FFu));
}

// ---------------------------------------------------------------- the display's tearing line and the system DMA

// The module's tearing line, on GPIO21: a pulse for each of its own refreshes. The player's and the camera's pictures
// wait for one; without it the driver gives up on each ("LCD DMA TIMEOUT") and can reset the phone. Made only while its
// interrupt is enabled.
#define TEAR_BANK   2u
#define TEAR_BIT    11u
#define TEAR_PERIOD (HZ / 60u)
static uint64_t g_tear;                 // the next one

static void tear_run(void)
{
    if (!(g_icv.mask[TEAR_BANK] >> TEAR_BIT & 1u)) {
        g_tear = NEVER;
        return;
    }
    if (g_now >= g_tear) {
        icv_line(&g_icv, TEAR_BANK, TEAR_BIT, 1);
        icv_line(&g_icv, TEAR_BANK, TEAR_BIT, 0);
        g_tear = NEVER;
    }
    if (g_tear == NEVER)
        g_tear = (g_now / TEAR_PERIOD + 1u) * TEAR_PERIOD;
}

// System DMA: a memory-to-display transfer is done at once, a card's block when the card is ready (mmc.c); any other
// start (a DSP's) stays pending
uint32_t sdma_reg(unsigned ch, uint32_t off) { return get32(R_SDMA + 0x40u * ch + off); }
uint32_t sdma_pa(uint32_t at) { return at >= 0x10000000u && at < 0x14000000u ? at - 0x04000000u : at; }
void sdma_done(unsigned ch, uint32_t pointer, uint32_t at)
{
    set32(R_SDMA + 0x40u * ch + pointer, at);
    set32(R_SDMA + 0x40u * ch + SDMA_CONTROL, 0);
    icv_line(&g_icv, 0, 8 + ch, 1);
}

void icv_raise(unsigned bank, unsigned bit) { icv_line(&g_icv, bank, bit, 1); }

static void sdma_write(uint32_t off, unsigned size, uint32_t v)
{
    uint32_t ch = off >> 6, r = R_SDMA + (off & ~0x3Fu), src, n;
    const uint32_t *p;

    if ((off & 0x3Fu) == 0)
        return;
    wr(g_regs + R_SDMA + off, size, v);
    if ((off & 0x3Fu) != SDMA_CONTROL || !(v & SDMA_START))
        return;
    mmc_moves();
    if ((get32(R_BRAIN + DRSR) >> 4 * ch & 0xFu) != 7u)
        return;
    src = sdma_pa(get32(r + SDMA_FROM));
    n = get32(r + SDMA_COUNT) + 1u;
    if (n > 0x10000u)
        n = 0x10000u;
    p = (const uint32_t *)plat_ram(src & ~3u, 4u * n);
    if (p)
        dif_dma(p, n);
    else
        mlog("SDMA: display transfer from %x", src);
    sdma_done(ch, SDMA_FROM, get32(r + SDMA_FROM) + 4u * n);
}

// ---------------------------------------------------------------- small blocks

// clocks, resets, routing: rows of OUTPUT / SET / CLEAR; SSR1 (+0x50) follows SCR
static uint32_t brain_read(uint32_t off, unsigned size)
{
    if ((off & ~3u) == SSR1) {
        uint32_t s = get32(R_BRAIN);

        return (s & 1u) << 29 | (s >> 2 & 1u) << 28 | ((s & 0x408u) == 0x408u ? 1u << 30 : 0u);
    }
    return rd(g_regs + R_BRAIN + off, size);
}

static void brain_write(uint32_t off, unsigned size, uint32_t v)
{
    uint32_t row = off & ~0xFu, col = off & 0xCu;

    if (col == 0 || row == SSR1) {
        wr(g_regs + R_BRAIN + off, size, v);
    } else if (col == 4) {
        set32(R_BRAIN + row, get32(R_BRAIN + row) | v);
    } else if (col == 8) {
        set32(R_BRAIN + row, get32(R_BRAIN + row) & ~v);
        if (row == CCR && (v & 1u << 23))
            g_sleep = 1;                // the CPU's clock is off until an interrupt
    }
}

// GenIO pins: set, clear and status addresses of three banks
static const uint8_t PUP[3][3] = { { 0x02, 0x04, 0x0A }, { 0x06, 0x08, 0x0C }, { 0x2C, 0x2E, 0x30 } };
static uint32_t g_pup[3];

// The camera's serial bus: CAM_HOLD pulls its two lines low, CAM_LINES reads them. No camera is on it: a line that is
// let go reads high, so nothing acknowledges and the phone reports a fault. Always low, it would wait for pictures.
#define CAM_LINES   0x0Cu
#define CAM_HOLD    0x10u
#define CAM_BUS     0x600u              // bit 9 the clock, bit 10 the data

static uint32_t pup_read(uint32_t off, unsigned size)
{
    if (off == CAM_LINES)
        return (g_pup[1] & ~CAM_BUS) | (~get16(R_PUP + CAM_HOLD) & CAM_BUS);
    for (unsigned k = 0; k < 3; k++)
        if (off == PUP[k][0] || off == PUP[k][1] || off == PUP[k][2])
            return g_pup[k];
    return rd(g_regs + R_PUP + off, size);
}

static void pup_write(uint32_t off, unsigned size, uint32_t v)
{
    for (unsigned k = 0; k < 3; k++) {
        if (off == PUP[k][0])
            g_pup[k] |= v;
        else if (off == PUP[k][1])
            g_pup[k] &= ~v;
    }
    wr(g_regs + R_PUP + off, size, v);
}

// two banks of 32 pins, 0x20 apart; DATADIR 1 = input, and inputs read 0
static struct { uint32_t out, dir; } g_gpio[2];

static uint32_t gpio_read(uint32_t o, unsigned size)
{
    unsigned k = o >> 5 & 1u;

    switch (o & 0x1Fu) {
    case 0x04: return g_gpio[k].out & ~g_gpio[k].dir;
    case 0x08: return g_gpio[k].out;
    case 0x14: return g_gpio[k].dir;
    default:   return rd(g_regs + o, size);
    }
}

static void gpio_write(uint32_t o, unsigned size, uint32_t v)
{
    unsigned k = o >> 5 & 1u;

    switch (o & 0x1Fu) {
    case 0x08: g_gpio[k].out = v; break;
    case 0x0C: g_gpio[k].out |= v; break;
    case 0x10: g_gpio[k].out &= ~v; break;
    case 0x14: g_gpio[k].dir = v; break;
    default:   wr(g_regs + o, size, v); break;
    }
}

// a DSP's memory interface: DMIFCR2 (+4) holds the DSP while any of bits 1, 3, 5, 7, 9 is set
#define DSP_HELD 0x02AAu
static void mif_write(unsigned k, uint32_t base, uint32_t off, unsigned size, uint32_t v)
{
    uint32_t was = get16(base + 4) & DSP_HELD, is;

    if (off != 0)
        wr(g_regs + base + off, size, v);
    is = get16(base + 4) & DSP_HELD;
    if (!was != !is)
        dsp_hold(k, is != 0);
}

// ---------------------------------------------------------------- the register space

static uint32_t g_tc[0x1000 / 4];

int dev_is(uint32_t pa)
{
    return (pa & 0xFFF00000u) == REGS || (pa >= NAND_PA && pa < NAND_PA + NAND_WINDOW) ||
           (pa >= TC_PA && pa < TC_PA + sizeof g_tc);
}

uint32_t dev_read(uint32_t pa, unsigned size)
{
    uint32_t o = pa - REGS, off = o & 0xFFu, v;

    if (pa < REGS)
        return pa < TC_PA ? nand_read(pa - NAND_PA, size) : rd((uint8_t *)g_tc + (pa - TC_PA), size);
    switch (o >> 8) {
    case 0xA10: case 0xA11: return icv_read(&g_icv, o & 0x1FFu);
    case 0xA20: case 0xA21: return icv_read(&g_ficv, o & 0x1FFu);
    case 0x480: case 0x481: return ctsi_read(o & 0x1FFu, size);
    case 0x482: return pup_read(off, size);
    case 0x484: g_moved = 1; return uif_read(off, size);
    case 0x485:                         // IRUSR bit 6 follows IRCSR bit 10: the infrared start-up waits for it
        return off == 0x12 ? get16(R_ACCIF + 0x10) :
               off == 0x14 ? (get16(R_ACCIF + 0x14) & ~0x40u) | (get16(R_ACCIF + 0x10) >> 4 & 0x40u) :
               rd(g_regs + o, size);
    case 0x488: g_moved = 1; return sim_read(off);
    case 0xC80: g_moved = 1; return mmc_read(off, size);
    case 0xA00: return brain_read(off, size);
    case 0xC00: return off < 0xA0u ? tm_read(&g_tm[off >> 5], off & 0x1Fu) : 0u;
    case 0xC50: return off < 0x40u ? tm_read(&g_tm[5 + (off >> 5)], off & 0x1Fu) : 0u;
    case 0xC70: return gpio_read(o, size);
    case 0xCB0: return dif_read(off, size);
    case 0x050: case 0x051: case 0x052: // PLLCR bit 0 reads as the lock, back one read after a write
        v = rd(g_regs + o, size);
        if (off == 0)
            g_regs[o] |= 1u;
        return v;
    case 0x054: return rd(g_regs + o, size) | (off == 0 ? 0x100u : 0u);
    default:    return rd(g_regs + o, size);
    }
}

void dev_write(uint32_t pa, unsigned size, uint32_t v)
{
    uint32_t o = pa - REGS, off = o & 0xFFu;

    if (size < 4)
        v &= size == 2 ? 0xFFFFu : 0xFFu;
    if (pa < REGS) {
        if (pa < TC_PA)
            nand_write(pa - NAND_PA, size, v);
        else
            wr((uint8_t *)g_tc + (pa - TC_PA), size, v);
        return;
    }
    switch (o >> 8) {
    case 0xA10: case 0xA11: icv_write(&g_icv, o & 0x1FFu, v); g_moved |= (o & 0x1C0u) == TEAR_BANK << 6; return;
    case 0xA20: case 0xA21: icv_write(&g_ficv, o & 0x1FFu, v); return;
    case 0x482: pup_write(off, size, v); return;
    case 0xA00: brain_write(off, size, v); return;
    case 0xCB0: dif_write(off, size, v); return;
    case 0x480: case 0x481: ctsi_write(o & 0x1FFu, size, v); break;
    case 0x484: uif_write(off, size, v); break;
    case 0x485:
        if (off == 0x10)
            set16(R_ACCIF + 0x10, get16(R_ACCIF + 0x10) | v);
        else if (off == 0x12)
            set16(R_ACCIF + 0x10, get16(R_ACCIF + 0x10) & ~v);
        else
            wr(g_regs + o, size, v);
        return;
    case 0x488: sim_write(off, v); break;
    case 0xA30: case 0xA31: sdma_write(o & 0x1FFu, size, v); g_moved = 1; return;
    case 0xC00: if (off < 0xA0u) tm_write(&g_tm[off >> 5], off & 0x1Fu, v); break;
    case 0xC50: if (off < 0x40u) tm_write(&g_tm[5 + (off >> 5)], off & 0x1Fu, v); break;
    case 0xC70: gpio_write(o, size, v); return;
    case 0xC80:
        wr(g_regs + o, size, v);
        mmc_write(off & ~3u);
        break;
    case 0x050: case 0x051: case 0x052: wr(g_regs + o, size, off == 0 ? v & ~1u : v); return;
    case 0x055: mif_write(0, R_MIF0, off, size, v); break;
    case 0x455: mif_write(1, R_MIF1, off, size, v); break;
    default: wr(g_regs + o, size, v); return;
    }
    g_moved = 1;
}

// ---------------------------------------------------------------- time and lines

void dev_moved(void) { g_moved = 1; }

void dev_run(void)
{
    if (!g_moved && g_now < g_next)
        return;
    g_moved = 0;
    if (g_now >= g_ct.next) {
        ctsi_raise(2, 7);
        ctsi_arm();
    }
    if (g_now >= g_ct.call) {
        ctsi_raise(2, 0);
        g_ct.call = g_now + call_period();
    }
    uem_run();
    flash_run();
    sim_run();
    mmc_run();
    dsp_run();
    tear_run();
    tm_run();
    g_next = least(least(least(g_ct.next, g_ct.call), least(uem_next(), flash_next())),
                   least(least(sim_next(), dsp_next()), least(mmc_next(), least(g_tear, g_tm[4].next))));
}

uint64_t dev_next(void) { return g_moved ? g_now : g_next; }

unsigned dev_lines(void) { return (icv_active(&g_icv) ? LINE_IRQ : 0u) | (icv_active(&g_ficv) ? LINE_FIQ : 0u); }

int dev_sleeping(void)
{
    int s = g_sleep;

    g_sleep = 0;
    return s;
}

unsigned dev_stopped(void) { return g_stop; }

void dev_init(uint32_t clock, uint32_t clock_regs)
{
    unsigned k;

    g_now = 0;
    g_next = 0;
    g_moved = 1;
    g_stop = STOP_NONE;
    g_sleep = 0;
    memset(g_regs, 0, PL_REGS_SIZE);
    memset(g_tc, 0, sizeof g_tc);
    memset(&g_icv, 0, sizeof g_icv);
    memset(&g_ficv, 0, sizeof g_ficv);
    g_tear = NEVER;
    memset(g_tm, 0, sizeof g_tm);
    memset(g_pup, 0, sizeof g_pup);
    memset(&g_ct, 0, sizeof g_ct);
    g_icv.follow = 1u << 26 | 1u << 7;
    g_ficv.follow = 1u << 27 | 1u << 20;

    set32(R_BRAIN, 4);                  // the boot stage before the firmware leaves SCR bit 2 set
    for (k = 0; k < 3; k++)
        set16(0x05000u + 0x100u * k, 1);
    set16(R_MIF0, 0x1052);              // the chip's id
    set16(R_MIF1, 0x1052);
    set16(R_MIF0 + 4, DSP_HELD);
    set16(R_MIF1 + 4, DSP_HELD);
    set16(R_PUP + 0x1E, 0x40);
    set16(R_UIF + 0x2A, 3);
    for (k = 0; k < 8; k++)
        set16(R_SDMA + 0x40u * k, 0x6E);
    for (k = 0; k < 2; k++) {
        g_gpio[k].out = 0;
        g_gpio[k].dir = 0xFFFFFFFFu;
    }
    for (k = 0; k < 7; k++)
        g_tm[k].next = NEVER;

    for (k = 0; k < 9; k++)
        g_ct.mask[k] = 0xFFFF;
    for (k = 0; k < sizeof g_ct.dsp_mask / 2; k++)
        g_ct.dsp_mask[k] = 0xFFFF;
    g_ct.pend[2] = SOFT_IRQS;
    set16(R_CTSI + CT_ENABLE, 0x18);
    set16(R_CTSI + CALL_TIMER, 0x2A51);
    g_ct.call = NEVER;
    set16(R_CTSI + MTPLR, 0x9F);
    set16(R_CTSI + 0x40, 0xFFFF);
    set16(R_CTSI + 0x42, 0xF);
    ctsi_arm();

    g_kb.held = 0;
    g_kb.op = 0;
    for (k = 0; k < 2; k++) {
        g_kb.level[k] = 0xFF;
        g_kb.isr[k] = g_kb.seen[k] = 0;
    }
    uem_init(clock, clock_regs);
    flash_init();
    lcd_init();
    sim_init();
    mmc_init();
    dsp_init();
}
