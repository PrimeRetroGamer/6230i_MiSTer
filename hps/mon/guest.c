// SPDX-License-Identifier: GPL-3.0-or-later
// The phone on A9 core 1. Its code runs natively at PL1, at its own addresses: the 6230i's page table maps every
// address to itself, so one fixed table serves it from the first instruction. The monitor gets control when the phone
//  - touches a device register or programs its NOR flash: not mapped, or read-only, so the access aborts and is made in
//    C;
//  - loads from an unaligned address: an ARMv4T rotates the word, so alignment checks are on and the load is made in C;
//  - runs a CP15 instruction (patch.c turned them into undefined ones);
//  - runs code it has just copied to RAM: its own CPU writes that memory through, the A9 keeps it in the data cache, so
//    the first fetch from a page aborts and the caches are written out;
//  - is interrupted: by the monitor's tick, or by its own line once it unmasks interrupts.
// Every way out ends in deliver(), which runs the devices up to now and enters the phone's interrupt vectors.
#include "mon.h"
#include "ldst.h"
#include "patch.h"
#include "../common/n6230i_card.h"

uint8_t *g_nor = (uint8_t *)MON_VA_OF(PL_NOR_BASE);
uint8_t *g_sim = (uint8_t *)MON_VA_OF(PL_SIM_BASE);
uint8_t *g_nand = (uint8_t *)MON_VA_OF(PL_NAND_BASE);
volatile uint8_t *g_nand_dirty = (volatile uint8_t *)MON_VA_OF(PL_NAND_DIRTY);
volatile uint32_t *g_dec = (volatile uint32_t *)MON_VA_OF(PL_DEC_BASE);
volatile uint32_t *g_net = (volatile uint32_t *)MON_VA_OF(PL_NET_BASE);
uint8_t *g_regs = (uint8_t *)MON_VA_OF(PL_REGS_BASE);

#define GUEST_END   0x10000000u         // the phone's addresses end below; the monitor's begin at MON_WIN_VA

// ---------------------------------------------------------------- memory

static const struct { uint32_t gpa, size, pa; } RAM[] = {
    { PL_SDRAM_GPA, PL_SDRAM_SIZE, PL_SDRAM_BASE }, { PL_IRAM_GPA, PL_IRAM_SIZE, PL_IRAM_BASE },
    { PL_ROMMB_GPA, 0x100000u, PL_ROMMB_BASE }, { PL_API_GPA, 0x1000u, PL_API_BASE },
    { PL_API_GPA + 0x10000u, 0x1000u, PL_API_BASE + 0x10000u },
};

uint8_t *plat_ram(uint32_t pa, uint32_t n)
{
    for (unsigned i = 0; i < sizeof RAM / sizeof RAM[0]; i++)
        if (pa >= RAM[i].gpa && pa - RAM[i].gpa < RAM[i].size && n <= RAM[i].size - (pa - RAM[i].gpa))
            return (uint8_t *)MON_VA_OF(RAM[i].pa) + (pa - RAM[i].gpa);
    return 0;
}

// Linux reads the flash from DDR; it is not in the L2, so cleaning core 1's own cache is enough
void plat_flash_changed(void *p, uint32_t n)
{
    uint32_t a = (uint32_t)p & ~31u, end = (uint32_t)p + n;

    for (; a < end; a += 32u)
        MCR15(0, 7, 10, 1, a);
    dsb();
}

// The memory card is a folder on Linux: n6230ictl's card worker has its sectors (n6230i_card.h). A reader that goes on
// where the last request ended gets 32 KB at once
#define CARD    ((volatile struct n6230icard_io *)MON_VA_OF(PL_CARD_IO))

uint32_t plat_card(void) { return CARD->sectors; }

int plat_card_io(int write, uint32_t sector, uint8_t *p, int first)
{
    static uint32_t lba, n;             // what the buffer holds
    static int asked, mine;             // a request is out; it is the caller's present one
    static uint64_t since;
    uint8_t *buf = (uint8_t *)MON_VA_OF(PL_CARD_BUF);

    if (first)
        mine = 0;
    if (asked) {
        if (CARD->response != CARD->request)
            return g_now - since < 5u * (uint64_t)HZ ? 0 : -1;
        dsb();
        asked = 0;
        if (CARD->error)
            n = 0;
        if (mine && (write || !n))
            return n ? 1 : -1;
        if (CARD->op == N6230ICARD_WRITE)
            n = 0;
    }
    if (!write && sector - lba < n) {
        memcpy(p, buf + 512u * (sector - lba), 512);
        return 1;
    }
    n = write ? 1u : sector == lba + n ? N6230ICARD_BATCH : 8u;
    if (n > CARD->sectors - sector)
        n = CARD->sectors - sector;
    lba = sector;
    if (write)
        memcpy(buf, p, 512);
    CARD->op = write ? N6230ICARD_WRITE : N6230ICARD_READ;
    CARD->lba = lba;
    CARD->count = n;
    dsb();
    CARD->request = CARD->request + 1u;
    asked = mine = 1;
    since = g_now;
    return 0;
}

#define TRACE_GPA   0x0C400000u                 // the firmware's trace window: 256 ports, written and never read

static volatile uint32_t *g_tt;
static uint32_t g_l2_iram[256] __attribute__((aligned(1024)));

void guest_map(volatile uint32_t *tt)
{
    static uint32_t l2_api[256] __attribute__((aligned(1024))), l2_trace[256] __attribute__((aligned(1024))),
                    l2_nand[256] __attribute__((aligned(1024)));
    static uint8_t sink[4096] __attribute__((aligned(4096)));
    uint32_t i, off = PL_MON_BASE - MON_VA_OF(PL_MON_BASE);     // the image's own addresses to physical ones

    g_tt = tt;
    for (i = 0; i < PL_NOR_SIZE; i += 0x100000u)
        tt[i >> 20] = (PL_NOR_BASE + i) | (i < PL_NOR_DATA ? MEM_OWB : MEM_ONC) | SECT_RO | SECT;
    for (i = 0; i < PL_SDRAM_SIZE; i += 0x100000u)
        tt[(PL_SDRAM_GPA + i) >> 20] = (PL_SDRAM_BASE + i) | MEM_OWB | SECT_RW | SECT | SECT_XN;
    tt[PL_IRAM_GPA >> 20] = ((uint32_t)g_l2_iram + off) | TABLE;
    tt[PL_ROMMB_GPA >> 20] = PL_ROMMB_BASE | MEM_OWB | SECT_RW | SECT;
    for (i = 0; i < 256; i++) {
        g_l2_iram[i] = (PL_IRAM_BASE + (i << 12)) | PAGE_OWB | PAGE_RW | PAGE | PAGE_XN;
        l2_api[i] = i == 0 || i == 0x10 ? (PL_API_BASE + (i << 12)) | PAGE_OWB | PAGE_RW | PAGE : 0u;
        l2_trace[i] = i < 0x40 ? ((uint32_t)sink + off) | PAGE_OWB | PAGE_RW | PAGE | PAGE_XN : 0u;
    }
    tt[PL_API_GPA >> 20] = ((uint32_t)l2_api + off) | TABLE;
    tt[TRACE_GPA >> 20] = ((uint32_t)l2_trace + off) | TABLE;
    // the OneNAND's buffers: read as memory, while a write still aborts and is made in flash.c
    l2_nand[0] = ((uint32_t)g_nand_window + off) | PAGE_OWB | PAGE_RO | PAGE | PAGE_XN;
    tt[NAND_PA >> 20] = ((uint32_t)l2_nand + off) | TABLE;
}

void guest_map_pack(void)
{
    for (uint32_t i = 0; i < PL_PACK_SIZE; i += 0x100000u)
        g_tt[(PL_PACK_GPA + i) >> 20] = (PL_PACK_BASE + i) | MEM_OWB | SECT_RO | SECT | SECT_XN;
    dsb();
    tlb_flush();
}

// The first fetch from a page of the on-chip RAM, or a megabyte of the SDRAM. The firmware (03.89) runs code from three
// pages and writes none of it again; code changed later would come with its own CP15 instructions. 0: this is no such
// fetch
static int first_fetch(uint32_t pc)
{
    volatile uint32_t *e;
    uint32_t xn;

    if (pc - PL_IRAM_GPA < PL_IRAM_SIZE) {
        e = &g_l2_iram[pc >> 12 & 0xFFu];
        xn = PAGE_XN;
    } else if (pc - PL_SDRAM_GPA < PL_SDRAM_SIZE) {
        e = &g_tt[pc >> 20];
        xn = SECT_XN;
    } else {
        return 0;
    }
    if (!(*e & xn))
        return 0;
    *e &= ~xn;
    icache_sync();
    tlb_flush();
    return 1;
}

// ---------------------------------------------------------------- the phone's registers and one memory access

static struct frame *g_f;

static uint32_t gr_get(unsigned mode, unsigned n)
{
    uint32_t b[7];

    if (n < 8u || (n < 13u && mode != MODE_FIQ))
        return g_f->r[n];
    bank_get(mode == MODE_USR ? MODE_SYS : mode, b);
    return b[n - 8u];
}

static void gr_set(unsigned mode, unsigned n, uint32_t v)
{
    uint32_t b[7];

    if (n < 8u || (n < 13u && mode != MODE_FIQ)) {
        g_f->r[n] = v;
        return;
    }
    if (mode == MODE_USR)
        mode = MODE_SYS;
    bank_get(mode, b);
    b[n - 8u] = v;
    bank_put(mode, b);
}

static void dev_access(uint32_t va, unsigned size, int write, uint32_t *d)
{
    if (write)
        dev_write(va, size, *d);
    else
        *d = dev_read(va, size);
}

// for ldst.c: nonzero if nothing is there
static uint32_t g_bad;
static uint32_t mem(uint32_t va, unsigned size, int write, uint32_t *d)
{
    uint8_t *p;

    if (dev_is(va)) {
        dev_access(va, size, write, d);
        return 0;
    }
    if (va < PL_NOR_SIZE && write) {
        time_update();                  // an erase takes time from here
        nor_write(va, *d & 0xFFFFu);
        g_count[N6230IT_NOR]++;
        return 0;
    }
    if (va >= TRACE_GPA && va < TRACE_GPA + 0x40000u) {
        if (!write)
            *d = 0;
        return 0;
    }
    p = va < PL_NOR_SIZE ? g_nor + va : plat_ram(va, size);
    if (!p) {
        g_bad = va;
        return 1;
    }
    if (size == 4) {
        if (write)
            *(uint32_t *)p = *d;
        else
            *d = *(uint32_t *)p;
    } else if (size == 2) {
        if (write)
            *(uint16_t *)p = (uint16_t)*d;
        else
            *d = *(uint16_t *)p;
    } else {
        if (write)
            *p = (uint8_t)*d;
        else
            *d = *p;
    }
    return 0;
}

static const struct ldst_ops OPS = { gr_get, gr_set, mem };

// The common device accesses without the general decoder: a register at the faulting address, no writeback, r0-r7.
// 0: not one of them
static int quick(struct frame *f, uint32_t insn, int thumb, uint32_t va)
{
    uint32_t rd, d;
    unsigned size;
    int load, sign = 0;

    if (thumb) {
        unsigned top = insn >> 12;

        rd = insn & 7u;
        load = insn >> 11 & 1u;
        if (top == 8) {
            size = 2;
        } else if (top == 6) {
            size = 4;
        } else if (top == 7) {
            size = 1;
        } else if (top == 5) {
            unsigned op = insn >> 9 & 7u;
            static const uint8_t sizes[8] = { 4, 2, 1, 1, 4, 2, 1, 2 };

            size = sizes[op];
            load = op >= 3;
            sign = op == 3 || op == 7;
        } else {
            return 0;
        }
    } else {
        rd = insn >> 12 & 15u;
        load = insn >> 20 & 1u;
        if (rd > 7)
            return 0;
        if ((insn & 0x0F200000u) == 0x05000000u)                // ldr/str{b} rd, [rn, #imm]
            size = insn >> 22 & 1u ? 1 : 4;
        else if ((insn & 0x0F2000F0u) == 0x010000B0u)           // ldrh/strh, immediate or register offset
            size = 2;
        else
            return 0;
    }
    if (load) {
        d = dev_read(va, size);
        if (size < 4)
            d &= size == 2 ? 0xFFFFu : 0xFFu;
        if (sign)
            d = size == 2 ? (uint32_t)(int16_t)d : (uint32_t)(int8_t)d;
        f->r[rd] = d;
    } else {
        dev_write(va, size, f->r[rd]);
    }
    return 1;
}

// ---------------------------------------------------------------- the way back to the phone

static void enter_exc(struct frame *f, uint32_t mode, uint32_t vec)
{
    exc_bank(mode, f->lr + 4u, f->spsr);
    f->lr = vec;
    f->spsr = (f->spsr & ~0x3Fu) | mode | PSR_I | (mode == MODE_FIQ ? PSR_F : 0u);
}

// who called: the words on the phone's stack that follow a Thumb bl in its flash
static void backtrace(const struct frame *f)
{
    uint32_t mode = f->spsr & 0x1Fu, n = 0;
    uint32_t sp, lr;

    if (mode == MODE_IRQ)               // its sp and lr may be the monitor's now
        return;
    sp = gr_get(mode, 13);
    lr = gr_get(mode, 14);
    const uint32_t *s = (const uint32_t *)plat_ram(sp & ~3u, 4);

    mlog("phone at %08x cpsr %08x lr %08x sp %08x, r0 %x %x %x %x", f->lr, f->spsr, lr, sp, f->r[0], f->r[1], f->r[2],
         f->r[3]);
    for (uint32_t i = 0; s && i < 256 && n < 16 && plat_ram((sp & ~3u) + 4u * i, 4); i++)
        if ((s[i] & 1u) && s[i] > 0x200u && s[i] < CODE_END &&
            *(const uint16_t *)(g_nor + (s[i] & ~1u) - 2u) >> 11 == 0x1Fu) {
            mlog("  from %08x", s[i]);
            n++;
        }
}

static void run_devices(struct frame *f)
{
    time_update();
    if (tick_due())
        mon_tick();
    dev_run();
    if (dev_stopped()) {
        g_f = f;
        backtrace(f);
        park(dev_stopped() == STOP_OFF ? N6230IPARK_OFF : N6230IPARK_RESET);
    }
}

// The phone goes on at f->lr, or in an interrupt of its own
static uint32_t enter(struct frame *f, int from_irq, unsigned lines)
{
    if ((lines & LINE_FIQ) && !(f->spsr & PSR_F)) {
        g_count[N6230IT_FIQ]++;
        enter_exc(f, MODE_FIQ, 0x1C);
        if (lines & LINE_IRQ)
            irq_line_pend();
        return TRAP_RESUME;
    }
    if (lines & LINE_IRQ) {
        if (f->spsr & PSR_I) {
            irq_line_pend();
        } else {
            g_count[N6230IT_IRQ]++;
            if (from_irq)
                return TRAP_FORWARD;
            enter_exc(f, MODE_IRQ, 0x18);
        }
    }
    return TRAP_RESUME;
}

// The end of every trap: f->lr is where the phone goes on. from_irq: the handler runs in the IRQ mode, whose link
// register the phone's own interrupt entry needs, so that one is left to vectors.S
uint32_t deliver(struct frame *f, int from_irq)
{
    uint64_t next, until;
    unsigned lines;
    uint32_t r;

    g_guest_pc = f->lr;
    g_guest_cpsr = f->spsr;
    run_devices(f);
    lines = dev_lines();
    if (dev_sleeping() && !lines) {
        uint64_t t0 = g_now;

        do {
            sleep_wait(~0ull);
            run_devices(f);
            lines = dev_lines();
        } while (!lines);
        g_count[N6230IT_SLEEP_MS] += (uint32_t)((g_now - t0) / (HZ / 1000u));
    }
    if (!lines && !(f->spsr & PSR_I)) {     // never inside what the phone does with its interrupts off
        until = limit_sleep();
        while (!lines && g_now < until) {
            sleep_wait(until);
            run_devices(f);
            lines = dev_lines();
        }
    }
    until = limit_next();
    next = dev_next();
    timer_arm(until < next ? until : next);
    r = enter(f, from_irq, lines);
    limit_out();
    return r;
}

static void ours(struct frame *f, uint32_t kind, uint32_t pc, uint32_t at, uint32_t status)  // a fault in the monitor?
{
    uint32_t mode = f->spsr & 0x1Fu;

    if (pc >= GUEST_END || mode == MODE_ABT || mode == MODE_UND)
        mon_fatal(kind, pc, f->spsr, at, status, f->r[12]);
}

static void __attribute__((noreturn)) lost(struct frame *f, uint32_t kind, uint32_t pc, uint32_t at, uint32_t status)
{
    const uint32_t *r = f->r;

    mlog("r0 %08x %08x %08x %08x %08x %08x %08x %08x", r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);
    mlog("r8 %08x %08x %08x %08x %08x sp %08x", r[8], r[9], r[10], r[11], r[12], gr_get(f->spsr & 0x1Fu, 13));
    backtrace(f);
    mon_fatal(kind, pc, f->spsr, at, status, gr_get(f->spsr & 0x1Fu, 14));
}

uint32_t trap_dabt_c(struct frame *f)
{
    uint32_t pc = f->lr - 8u, dfsr = MRC15(0, 5, 0, 0), va = MRC15(0, 6, 0, 0),
             fs = (dfsr & 0xFu) | (dfsr >> 6 & 0x10u);
    int thumb = (f->spsr & PSR_T) != 0;
    uint32_t insn, next;
    int r;

    limit_in();
    ours(f, FK_DABT, pc, va, dfsr);
    g_f = f;
    insn = thumb ? *(const uint16_t *)pc : *(const uint32_t *)pc;
    if ((fs == 5 || fs == 7) && dev_is(va)) {
        time_update();
        g_count[N6230IT_DEV]++;
        if (quick(f, insn, thumb, va)) {
            f->lr = pc + (thumb ? 2u : 4u);
            return deliver(f, 0);
        }
    } else if (fs == 1) {
        g_count[N6230IT_ALIGN]++;
    } else if (fs != 5 && fs != 7 && fs != 0xD && fs != 0xF) {
        lost(f, FK_DABT, pc, va, dfsr);
    }
    r = ldst_exec(insn, thumb, pc, f->spsr, &OPS, &next);
    if (r != LDST_DONE)
        lost(f, r == LDST_FAULT ? FK_UNMAPPED : FK_EMUL, pc, r == LDST_FAULT ? g_bad : va, insn);
    f->lr = next;
    return deliver(f, 0);
}

uint32_t trap_pabt_c(struct frame *f)
{
    uint32_t pc = f->lr - 4u, at = MRC15(0, 6, 0, 2), ifsr = MRC15(0, 5, 0, 1), fs = ifsr & 0x40Fu;

    limit_in();
    ours(f, FK_PABT, pc, at, ifsr);
    g_f = f;
    if ((fs != 0xD && fs != 0xF) || !first_fetch(at))
        lost(f, FK_PABT, pc, at, ifsr);
    f->lr = pc;
    return deliver(f, 0);
}

static uint32_t reg_get(unsigned n) { return gr_get(g_f->spsr & 0x1Fu, n); }
static void reg_set(unsigned n, uint32_t v) { gr_set(g_f->spsr & 0x1Fu, n, v); }

uint32_t trap_und_c(struct frame *f)
{
    int thumb = (f->spsr & PSR_T) != 0;
    uint32_t pc = f->lr - (thumb ? 2u : 4u), w, v, mode = f->spsr & 0x1Fu;
    int r;

    limit_in();
    ours(f, FK_UND, pc, 0, 0);
    g_f = f;
    if (thumb && install_trap(&pc, reg_get, reg_set)) {
        f->lr = pc;
        return deliver(f, 0);
    }
    w = thumb ? *(const uint16_t *)pc : *(const uint32_t *)pc;
    if (thumb || !PATCH_IS(w))
        lost(f, FK_UND, pc, pc, w);
    v = gr_get(mode, patch_reg(PATCH_INDEX(w)));
    r = patch_run(PATCH_INDEX(w), &v);
    if (r < 0)
        lost(f, FK_UND, pc, pc, w);
    g_count[N6230IT_CP15]++;
    gr_set(mode, patch_reg(PATCH_INDEX(w)), v);
    if (r)
        icache_sync();
    return deliver(f, 0);                   // f->lr already points behind the instruction
}

// ---------------------------------------------------------------- the start

// boot ROM entries the firmware calls (Thumb); the ROM itself has never been dumped
static const struct { uint16_t at, op[2]; } STUBS[] = {
    { 0xF8E, { 0x4770, 0x4770 } },          // bx lr, twice: 0xF8E and 0xF90
    { 0xF9C, { 0x2080, 0x4770 } },          // movs r0, #0x80; bx lr: a sold phone. Bits 0, 1 and 4 show the net monitor
    { 0xFA4, { 0x2000, 0x4770 } },          // movs r0, #0; bx lr
    { 0xFA8, { 0x4770, 0xDEFE } },
};

void guest_boot(void)
{
    uint32_t entry = *(uint32_t *)(g_nor + 0x20);   // the reset slot holds 0; its address word is the entry
    uint16_t *rom = (uint16_t *)MON_VA_OF(PL_ROMMB_BASE);
    int n;

    for (unsigned i = 0; i < sizeof RAM / sizeof RAM[0]; i++) {
        uint32_t *w = (uint32_t *)MON_VA_OF(RAM[i].pa), *end = w + RAM[i].size / 4u;

        while (w < end)
            *w++ = 0;
    }
    for (unsigned i = 0; i < 0x800; i++)
        rom[i] = 0xDEFE;                    // undefined
    for (unsigned i = 0; i < sizeof STUBS / sizeof STUBS[0]; i++)
        for (unsigned k = 0; k < 2; k++)
            rom[STUBS[i].at / 2 + k] = STUBS[i].op[k];
    patch_reset();
    n = patch_nor(g_nor);
    if (n <= 0 || entry >= PL_NOR_DATA)
        mon_fatal(FK_BOOT, entry, 0, 0, (uint32_t)n, 0);
    time_update();                          // sets the global timer's mark; dev_init puts the phone's clock to 0
    dev_init(ST->clock, ST->clock_regs);
    present_reset();
    icache_sync();
    mlog("phone: %u CP15 traps, entry %08x", (uint32_t)n, entry);
    ST->guest = 1;
    dsb();
    guest_enter(entry, 0xC0u | MODE_SVC);
}
