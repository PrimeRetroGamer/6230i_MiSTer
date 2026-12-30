// SPDX-License-Identifier: GPL-3.0-or-later
// The 6230i monitor on Cortex-A9 core 1 (taken from Linux by n6230ictl, hps/ctl/cpu1.c): it maps the memory, starts the
// phone (guest.c), keeps a heartbeat, and parks on request. Entry in start.S, trap entry in vectors.S.
#include "mon.h"

_Static_assert((int)NET_SEND == (int)N6230ISET_SEND && (int)NET_SENT == (int)N6230ISET_SENT, "the settings' states");

#ifndef MON_VERSION
#define MON_VERSION "dev"
#endif

// the A9's private timer and GIC interface: the tick on PPI 29, and an SGI to ourselves as the phone's interrupt line
#define PTIMER      PERIPH(PL_PTIMER_BASE)
#define GICC        PERIPH(PL_GICC_BASE)
#define GICD        PERIPH(PL_GICD_BASE)
enum { PT_LOAD = 0x0, PT_CONTROL = 0x8, PT_STATUS = 0xC };
enum { GICC_CTLR = 0x0, GICC_PMR = 0x4, GICC_IAR = 0xC, GICC_EOIR = 0x10 };
enum { GICD_ENABLE = 0x100, GICD_DISABLE = 0x180, GICD_UNPEND = 0x280, GICD_PRIORITY = 0x400, GICD_SGI = 0xF00 };
enum { L2_SYNC = 0x730, L2_INVALIDATE = 0x770, L2_CLEAN_INVALIDATE = 0x7F0 };       // by physical address
#define TICK_ID     29u
#define LINE_ID     15u
#define TICKS       (HZ / 1000u)            // the monitor's own tick: 1 ms of the phone's time
#define HB_TICKS    10u                     // a heartbeat every so many of them

uint32_t g_count[N6230IT_N], g_guest_pc, g_guest_cpsr;
static uint32_t g_gicc_ctlr, g_gicc_pmr, g_prio_tick, g_prio_line;
static int g_tick_on, g_line_pending;
static uint64_t g_armed, g_tick_at;
static uint32_t g_gt_last, g_gt_frac;

void *memcpy(void *d, const void *s, size_t n)
{
    uint8_t *a = d;
    const uint8_t *b = s;

    while (n--)
        *a++ = *b++;
    return d;
}

void *memset(void *d, int c, size_t n)
{
    uint8_t *a = d;

    while (n--)
        *a++ = (uint8_t)c;
    return d;
}

// ---------------------------------------------------------------- memory

// What only core 1 uses while it runs. The phone's own mappings (guest.c guest_map) must say the same: two views of a
// page that differ in the L2 read each other's old data
static const struct { uint32_t lo, hi; } OWB[] = {
    { PL_MON_BASE, PL_SHARED_BASE }, { PL_NOR_BASE, PL_OWB_NOR_HI }, { PL_SDRAM_BASE, PL_API_BASE + PL_API_SIZE },
    { PL_PACK_BASE, PL_PACK_BASE + PL_PACK_SIZE }, { PL_REGS_BASE, PL_REGS_BASE + PL_REGS_SIZE },
};
enum { OWB_MONITOR, OWB_PHONE };            // the image and the tables; from here on the phone's

static int outer_wb(uint32_t pa)
{
    for (unsigned i = 0; i < sizeof OWB / sizeof OWB[0]; i++)
        if (pa >= OWB[i].lo && pa < OWB[i].hi)
            return 1;
    return 0;
}

// one L2 operation over all of it from entry first on
static void l2_owb(uint32_t op, unsigned first)
{
    volatile uint32_t *r = (volatile uint32_t *)(PERIPH(PL_L2C_PA) + op);

    dsb();
    for (unsigned i = first; i < sizeof OWB / sizeof OWB[0]; i++)
        for (uint32_t pa = OWB[i].lo; pa < OWB[i].hi; pa += 32u)
            *r = pa;
    wr32(PERIPH(PL_L2C_PA) + L2_SYNC, 0);
    dsb();
}

void icache_sync(void)
{
    dcache_clean_all();
    dsb();
    MCR15(0, 7, 5, 0, 0);
    MCR15(0, 7, 5, 6, 0);
    dsb();
    isb();
}

void tlb_flush(void)
{
    dsb();
    MCR15(0, 8, 7, 0, 0);
    MCR15(0, 7, 5, 6, 0);
    dsb();
    isb();
}

// start.S mapped the image and the table; this maps the whole window, the A9's registers and the phone's memory
static void map_window(void)
{
    volatile uint32_t *tt = (volatile uint32_t *)MON_VA_OF(PL_TT_BASE);

    tt[MON_PERIPH_VA >> 20] = 0xFFF00000u | MEM_DEV | SECT_XN | SECT_RW | SECT;
    dcache_clean_all();
    tlb_flush();
    // an earlier run's lines must not hide what n6230ictl has just written to the DDR. The image and the tables are in
    // use: start.S did theirs
    l2_owb(L2_INVALIDATE, OWB_PHONE);
    for (uint32_t pa = MON_WIN_PA; pa < PL_WIN_END; pa += 0x100000u) {
        uint32_t a = pa >= PL_SHARED_BASE && pa < PL_REGS_BASE ? MEM_NC : outer_wb(pa) ? MEM_OWB : MEM_ONC;

        tt[MON_VA_OF(pa) >> 20] = pa | a | (pa == PL_MON_BASE ? 0u : SECT_XN) | SECT_RW | SECT;
    }
    guest_map(tt);
    tt[PL_MON_BASE >> 20] = 0;              // start.S's mapping of the image at its load address
    dcache_clean_all();
    tlb_flush();
}

// ---------------------------------------------------------------- time, tick and park

// the phone's 26 MHz from the 200 MHz global timer. 0.13 as a 32-bit fraction is short by one part in 10^9; called at
// least every tick, so the counter's low word is enough
void time_update(void)
{
    uint32_t lo = rd32(PERIPH(PL_GTIMER_PA));
    uint64_t t = (uint64_t)(lo - g_gt_last) * 558345748u + g_gt_frac;

    g_gt_last = lo;
    g_gt_frac = (uint32_t)t;
    g_now += t >> 32;
}

static uint32_t prio(uint32_t id) { return *(volatile uint8_t *)(GICD + GICD_PRIORITY + id); }
static void set_prio(uint32_t id, uint32_t v) { *(volatile uint8_t *)(GICD + GICD_PRIORITY + id) = (uint8_t)v; }

// core 1's GIC interface and private timer belong to Linux; tick_stop gives them back as they were
static void gic_tick_start(void)
{
    g_gicc_ctlr = rd32(GICC + GICC_CTLR);
    g_gicc_pmr = rd32(GICC + GICC_PMR);
    g_prio_tick = prio(TICK_ID);
    g_prio_line = prio(LINE_ID);
    wr32(PTIMER + PT_CONTROL, 0);
    wr32(PTIMER + PT_STATUS, 1);
    set_prio(TICK_ID, 0xA0);
    set_prio(LINE_ID, 0xA0);
    wr32(GICD + GICD_ENABLE, 1u << TICK_ID | 1u << LINE_ID);
    wr32(GICC + GICC_PMR, 0xF0);
    wr32(GICC + GICC_CTLR, g_gicc_ctlr | 1u);
    g_tick_on = 1;
    g_armed = g_tick_at = 0;
    timer_arm(0);
}

static void tick_stop(void)
{
    if (!g_tick_on)
        return;
    wr32(PTIMER + PT_CONTROL, 0);
    wr32(PTIMER + PT_STATUS, 1);
    wr32(GICD + GICD_UNPEND, 1u << TICK_ID | 1u << LINE_ID);
    for (unsigned i = 0; i < 64u; i++) {    // whatever is still pending: Linux must not see it
        uint32_t iar = rd32(GICC + GICC_IAR);

        if ((iar & 0x3FFu) >= 1020u)
            break;
        wr32(GICC + GICC_EOIR, iar);
    }
    wr32(GICD + GICD_DISABLE, 1u << TICK_ID);
    set_prio(TICK_ID, g_prio_tick);
    set_prio(LINE_ID, g_prio_line);
    wr32(GICC + GICC_PMR, g_gicc_pmr);
    wr32(GICC + GICC_CTLR, g_gicc_ctlr);
    g_tick_on = 0;
}

// the private timer, one shot, at the earlier of `next` and the monitor's tick
void timer_arm(uint64_t next)
{
    uint64_t d;

    if (rd32(PTIMER + PT_STATUS) & 1u)      // already fired: setting it again would lose the tick
        return;
    if (next > g_tick_at)
        next = g_tick_at;
    if (next == g_armed && next > g_now)
        return;
    g_armed = next;
    d = next > g_now ? (next - g_now) * 100u / 13u : 0u;
    if (d < 200u)
        d = 200u;                           // 1 us
    wr32(PTIMER + PT_CONTROL, 0);
    wr32(PTIMER + PT_STATUS, 1);
    wr32(PTIMER + PT_LOAD, (uint32_t)d);
    wr32(PTIMER + PT_CONTROL, 0x5);
}

int tick_due(void) { return g_now >= g_tick_at; }

static void status_publish(void)
{
    for (unsigned i = 0; i < N6230IT_N; i++)
        ST->count[i] = g_count[i];
    ST->guest_pc = g_guest_pc;
    ST->guest_cpsr = g_guest_cpsr;
    ST->phone_ms = (uint32_t)(g_now / (HZ / 1000u));
    ST->nor_gen = g_nor_gen;
    ST->nand_gen = g_nand_gen;
    ST->sim_gen = g_sim_gen;
    ST->settings = g_net_settings;
    g_net_signal = ST->signal;
    ST->clock_now = uem_clock();
    ST->clock_regs_now = uem_clock_regs();
}

// Keys: the core's and n6230ictl's. A press lasts at least KEY_MIN for the phone, whose keypad scan would miss a tap.
#define KEY_MIN     (HZ / 16u)

static void keys_poll(void)
{
    static uint64_t since[N6230IK_COUNT];
    static uint32_t given;
    uint32_t now, k;

    now = ST->keys;
    if (rd32(MON_VA_OF(PL_CORE_MAGIC)) == N6230I_CORE_MAGIC)
        now |= rd32(MON_VA_OF(PL_CORE_KEYS));
    now &= (1u << N6230IK_COUNT) - 1u;
    if (now == given)
        return;
    for (k = 0; k < N6230IK_COUNT; k++) {
        uint32_t b = 1u << k;

        if (now & ~given & b)
            since[k] = g_now;
        else if ((given & ~now & b) && g_now - since[k] < KEY_MIN)
            now |= b;                       // let go too soon: held a little longer
    }
    given = now;
    dev_keys(now);
}

// once a millisecond of the phone's time, from whichever trap comes first after it
void mon_tick(void)
{
    static uint32_t n;

    g_tick_at = g_now + TICKS;
    g_count[N6230IT_TICK]++;
    if (ST->park_req) {
        mlog("park requested, phone at %08x", g_guest_pc);
        park(N6230IPARK_REQUEST);
    }
    keys_poll();
    limit_tick();
    install_tick();
    present_tick();
    if (++n >= HB_TICKS) {
        n = 0;
        status_publish();
        ST->heartbeat++;
    }
}

void irq_line_pend(void)
{
    if (g_line_pending)
        return;
    g_line_pending = 1;
    wr32(GICD + GICD_SGI, 2u << 24 | LINE_ID);  // to this core only
}

// The phone stopped its CPU clock, or is ahead of its speed limit: the core sleeps until the next event. The caller
// looks at the lines
void sleep_wait(uint64_t until)
{
    uint64_t next = dev_next();

    timer_arm(until < next ? until : next);
    dsb();
    __asm__ volatile("wfi" : : : "memory");
    if (rd32(PTIMER + PT_STATUS) & 1u) {
        wr32(PTIMER + PT_STATUS, 1);
        wr32(GICD + GICD_UNPEND, 1u << TICK_ID);
        g_armed = 0;
    }
}

// Give core 1 back: restore its GIC interface, write the caches out to DDR, tell n6230ictl and wait to be reset
void __attribute__((noreturn)) park(uint32_t reason)
{
    uint64_t t0;

    __asm__ volatile("cpsid aif");
    tick_stop();
    flash_settle();
    *(volatile uint32_t *)MON_VA_OF(PL_CORE_PUB) = 0;       // the screen of a stopped phone is black
    status_publish();
    ST->park_reason = reason;
    t0 = gtime();
    dcache_clean_inv_all();
    dsb();
    l2_owb(L2_CLEAN_INVALIDATE, OWB_MONITOR);
    mlog("parked, reason %u: caches written out in %u ms", reason, (uint32_t)((gtime() - t0) / GT_PER_MS));
    dsb();
    ST->state = N6230IST_PARKED;
    dsb();
    for (;;)
        __asm__ volatile("wfe");
}

void __attribute__((noreturn)) mon_fatal(uint32_t kind, uint32_t pc, uint32_t cpsr, uint32_t at, uint32_t status,
                                         uint32_t lr)
{
    const uint32_t v[6] = { kind, pc, cpsr, at, status, lr };

    for (unsigned i = 0; i < 6; i++)
        ST->fault[i] = v[i];
    mlog("fault %u at %08x cpsr %08x lr %08x: address %08x, status %08x", kind, pc, cpsr, lr, at, status);
    park(N6230IPARK_FATAL);
}

// IRQ while the phone runs: the tick, or its own line now that it unmasked interrupts
uint32_t trap_irq_c(struct frame *f)
{
    uint32_t iar = rd32(GICC + GICC_IAR), id = iar & 0x3FFu, r;

    limit_in();
    // at once, before anything that may park: Linux's core must not hang on it
    if (id < 1020u)
        wr32(GICC + GICC_EOIR, iar);
    if (id == TICK_ID) {
        wr32(PTIMER + PT_STATUS, 1);
        g_armed = 0;
    } else if (id == LINE_ID) {
        g_line_pending = 0;
    }
    f->lr -= 4u;
    r = deliver(f, 1);
    if (r == TRAP_FORWARD)
        f->lr += 4u;
    return r;
}

void trap_fiq_c(uint32_t lr, uint32_t spsr) { mon_fatal(FK_FIQ, lr - 4u, spsr, 0, 0, 0); }

void mon_main(void)
{
    static const char v[16] = MON_VERSION;

    map_window();
    log_init();
    for (unsigned i = 0; i < sizeof v; i++)
        ST->version[i] = v[i];
    ST->park_reason = N6230IPARK_NONE;       // park_req stays: n6230ictl cleared it, and may have asked again since
    ST->heartbeat = 0;
    ST->guest = 0;
    g_net_settings = ST->settings;
    ST->state = N6230IST_RUN;
    dsb();
    ST->magic = N6230IST_MAGIC;
    mlog("6230i monitor %s on core %u: midr %08x sctlr %08x actlr %08x", v, MRC15(0, 0, 0, 5) & 3u, MRC15(0, 0, 0, 0),
         MRC15(0, 1, 0, 0), MRC15(0, 1, 0, 1));
    if (ST->park_req)
        park(N6230IPARK_REQUEST);
    limit_init();
    gic_tick_start();
    guest_boot();
}
