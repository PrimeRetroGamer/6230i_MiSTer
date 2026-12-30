// SPDX-License-Identifier: GPL-3.0-or-later
// The phone's two flash chips.
#include "regs.h"
#include "../common/n6230i_platform.h"

uint32_t g_nor_gen, g_nand_gen;

// ---------------------------------------------------------------- the OneNAND: Samsung, 256 Mbit
// Its boot RAM and two buffers of two sectors each, their spares, and its registers. The first page, with the boot RAM
// and the buffers, is also plain memory to the phone, but for reading only (guest.c). Every operation is done at once.

#define ON_BUFFERS  0x400u              // after the boot RAM
#define ON_BUFFER_SPARES 0x10020u
enum { ON_MAKER = 0x1E000, ON_DEVICE = 0x1E002, ON_VERSION = 0x1E004, ON_DATA_SIZE = 0x1E006, ON_BOOT_SIZE = 0x1E008,
       ON_BUFFER_COUNT = 0x1E00A, ON_BLOCK = 0x1E200, ON_SECTOR = 0x1E20E, ON_START = 0x1E400, ON_COMMAND = 0x1E440,
       ON_CONFIG = 0x1E442, ON_STATUS = 0x1E480, ON_DONE = 0x1E482, ON_PROTECTION = 0x1E49C };
enum { ON_LOAD = 0x00, ON_LOAD_SPARE = 0x13, ON_UNLOCK = 0x23, ON_UNLOCK_ALL = 0x27, ON_LOCK = 0x2A, ON_PROGRAM = 0x80,
       ON_PROGRAM_SPARE = 0x1A, ON_ERASE = 0x94, ON_ERASE_MORE = 0x95, ON_RESET = 0xF0, ON_RESET_ALL = 0xF3 };
#define DONE        0x8000u             // ON_DONE: any command, and which kind
enum { DONE_RESET = 0x10, DONE_ERASE = 0x20, DONE_PROGRAM = 0x40, DONE_LOAD = 0x80 };

uint8_t g_nand_window[NAND_WINDOW] __attribute__((aligned(4096)));

static void copy(uint8_t *d, const uint8_t *s, uint32_t n)
{
    for (; n; n -= 4, d += 4, s += 4)
        *(uint32_t *)d = *(const uint32_t *)s;
}

static uint32_t on_get(uint32_t r) { return *(uint16_t *)(g_nand_window + r); }
static void on_set(uint32_t r, uint32_t v) { *(uint16_t *)(g_nand_window + r) = (uint16_t)v; }

static void nand_changed(uint32_t block, uint8_t *p, uint32_t n)
{
    plat_flash_changed(p, n);
    g_nand_dirty[block] = 1;            // after the data: n6230ictl clears it before it reads that
    g_nand_gen++;
}

static void nand_reset(void)
{
    static const struct { uint32_t at; uint16_t v; } start[] = {
        { ON_MAKER, 0xEC }, { ON_DEVICE, 0x10 }, { ON_VERSION, 0x100 }, { ON_DATA_SIZE, 0x400 },
        { ON_BOOT_SIZE, 0x200 }, { ON_BUFFER_COUNT, 0x201 },
        { ON_CONFIG, 0x40C0 }, { ON_STATUS, 0 },
        { ON_DONE, DONE | DONE_RESET }, { ON_PROTECTION, 4 },
    };

    for (unsigned i = 0; i < sizeof start / sizeof start[0]; i++)
        on_set(start[i].at, start[i].v);
    copy(g_nand_window, g_nand, 512);           // the boot RAM: the first page
    copy(g_nand_window + 512, g_nand + PL_NAND_CELL, 512);
}

// one sector between a buffer and the array
static void nand_sector(uint32_t op, uint32_t sector, uint32_t buffer)
{
    uint8_t *a = g_nand + sector * PL_NAND_CELL, *d = g_nand_window + ON_BUFFERS + buffer * 512u,
            *s = g_nand_window + ON_BUFFER_SPARES + buffer * 16u;

    if (op == ON_LOAD || op == ON_LOAD_SPARE) {
        if (op == ON_LOAD)
            copy(d, a, 512);
        copy(s, a + 512, 16);
        return;
    }
    if (op == ON_PROGRAM)
        for (uint32_t i = 0; i < 512; i += 4)
            *(uint32_t *)(a + i) &= *(uint32_t *)(d + i);
    for (uint32_t i = 0; i < 16; i += 4)
        *(uint32_t *)(a + 512 + i) &= *(uint32_t *)(s + i);
    nand_changed(sector / PL_NAND_SECTORS, a, PL_NAND_CELL);
}

static void nand_command(uint32_t op)
{
    uint32_t block = on_get(ON_BLOCK) % PL_NAND_BLOCKS, at = on_get(ON_SECTOR), start = on_get(ON_START), kind = 0;
    uint32_t sector = block * PL_NAND_SECTORS + (at >> 2 & 63u) * 2u + (at & 1u);
    uint32_t buffer = (start >> 9 & 2u) + (start >> 8 & 1u), n = start & 3u;    // which of two, which half

    switch (op) {
    case ON_LOAD: case ON_LOAD_SPARE: case ON_PROGRAM: case ON_PROGRAM_SPARE:
        for (uint32_t i = 0; i < (n == 1u ? 1u : 2u) && sector + i < PL_NAND_BLOCKS * PL_NAND_SECTORS; i++)
            nand_sector(op, sector + i, (buffer + i) % 4u);
        kind = op == ON_LOAD || op == ON_LOAD_SPARE ? DONE_LOAD : DONE_PROGRAM;
        break;
    case ON_ERASE: case ON_ERASE_MORE:
        for (uint32_t i = 0; i < PL_NAND_BLOCK; i += 4)
            *(uint32_t *)(g_nand + block * PL_NAND_BLOCK + i) = 0xFFFFFFFFu;
        nand_changed(block, g_nand + block * PL_NAND_BLOCK, PL_NAND_BLOCK);
        kind = DONE_ERASE;
        break;
    case ON_RESET: case ON_RESET_ALL:
        nand_reset();
        return;
    case ON_UNLOCK: case ON_UNLOCK_ALL: case ON_LOCK:
        break;
    default:
        mlog("OneNAND: unknown command %x", op);
    }
    on_set(ON_STATUS, 0);
    on_set(ON_DONE, DONE | kind);
}

uint32_t nand_read(uint32_t off, unsigned size) { return rd(g_nand_window + off, size); }

void nand_write(uint32_t off, unsigned size, uint32_t v)
{
    if (off < ON_BUFFERS) {             // the boot RAM takes commands only
        if ((v & 0xFFu) == ON_RESET)
            nand_reset();
        return;
    }
    if (off == ON_DONE)
        v &= on_get(ON_DONE);           // only a written 0 clears a bit
    if (off >= ON_MAKER && off <= ON_BUFFER_COUNT)
        return;
    wr(g_nand_window + off, size, v);
    if (off == ON_COMMAND)
        nand_command(v & 0xFFFFu);
}

// ---------------------------------------------------------------- the NOR's command set (AMD's)
// Reads never come here: the array is plain memory to the phone, so it is patched while an id is read out, and while a
// block is being erased. The firmware starts an erase and then waits, without end, to see the chip busy.

enum { NOR_UNLOCK_1 = 0xAA, NOR_UNLOCK_2 = 0x55, NOR_READ_ID = 0x90, NOR_PROGRAM = 0xA0, NOR_ERASE = 0x80,
       NOR_ERASE_BLOCK = 0x30, NOR_SUSPEND = 0xB0, NOR_RESET = 0xF0, NOR_RESET_ALSO = 0xFF };
#define NOR_BUSY    0x0008u             // the status word during an erase: bits 7, 5 (failed) low, bit 3 (begun) high
#define ERASE_TIME  (HZ / 100u)         // longer than any trap keeps the phone from looking; the real chip needs 0.7 s

static struct {
    uint8_t n, program, erase, id;
    uint32_t id_at;
    uint16_t saved[4] __attribute__((aligned(4)));
    uint16_t *busy;                     // the word that shows the status of the erase under way, or 0
    uint64_t busy_until;
} g_nc;

void flash_settle(void)
{
    if (!g_nc.busy)
        return;
    *g_nc.busy = 0xFFFF;
    plat_flash_changed(g_nc.busy, 2);
    g_nc.busy = 0;
    g_nor_gen++;
}

void flash_run(void)
{
    if (g_now >= g_nc.busy_until)
        flash_settle();
}

uint64_t flash_next(void) { return g_nc.busy ? g_nc.busy_until : NEVER; }

void nor_write(uint32_t pa, uint32_t v)
{
    static const uint16_t jedec[4] = { 0x00EC, 0x22F8, 0x0000, 0x001D };    // Samsung K5N28168TA
    uint16_t *w = (uint16_t *)(g_nor + (pa & ~1u));
    uint32_t cmd = v & 0xFFu;

    if (g_nc.busy) {                    // paused, it is over: the erase the phone goes on with has nothing left
        if (cmd == NOR_SUSPEND)
            flash_settle();
        return;
    }
    if (g_nc.program) {
        g_nc.program = 0;
        *w &= (uint16_t)v;
        plat_flash_changed(w, 2);
        g_nor_gen++;
        return;
    }
    if (cmd == NOR_RESET || (cmd == NOR_RESET_ALSO && !g_nc.n && !g_nc.erase)) {
        if (g_nc.id) {                  // DDR may have the id by now, and so may a save
            copy(g_nor + g_nc.id_at, (uint8_t *)g_nc.saved, sizeof g_nc.saved);
            plat_flash_changed(g_nor + g_nc.id_at, sizeof g_nc.saved);
            g_nor_gen++;
        }
        g_nc.id = g_nc.n = g_nc.erase = 0;
    } else if (g_nc.erase && (cmd == NOR_UNLOCK_1 || cmd == NOR_UNLOCK_2)) {
        ;
    } else if (g_nc.erase && cmd == NOR_ERASE_BLOCK) {
        uint32_t n = pa >= 0xFF0000u ? 0x2000u : 0x10000u;
        uint32_t *p = (uint32_t *)(g_nor + (pa & ~(n - 1u)));

        g_nc.erase = 0;
        for (uint32_t i = 0; i < n / 4u; i++)
            p[i] = 0xFFFFFFFFu;
        plat_flash_changed(p, n);
        *w = NOR_BUSY;
        g_nc.busy = w;
        g_nc.busy_until = g_now + ERASE_TIME;
        dev_moved();
        g_nor_gen++;
    } else if ((!g_nc.erase && g_nc.n == 0 && cmd == NOR_UNLOCK_1) || (g_nc.n == 1 && cmd == NOR_UNLOCK_2)) {
        g_nc.n++;
    } else if (g_nc.n == 2 && cmd == NOR_READ_ID) {
        uint16_t *p;

        g_nc.n = 0;
        if (!g_nc.id) {
            g_nc.id = 1;
            g_nc.id_at = pa & ~0xFFFFu;
            p = (uint16_t *)(g_nor + g_nc.id_at);
            for (unsigned i = 0; i < 4; i++) {
                g_nc.saved[i] = p[i];
                p[i] = jedec[i];
            }
        }
    } else if (g_nc.n == 2 && cmd == NOR_PROGRAM) {
        g_nc.n = 0;
        g_nc.program = 1;
    } else if (g_nc.n == 2 && cmd == NOR_ERASE) {
        g_nc.n = 0;
        g_nc.erase = 1;
    } else {
        g_nc.n = g_nc.erase = 0;        // block locking and the like
    }
}

void flash_init(void)
{
    memset(g_nand_window, 0, sizeof g_nand_window);
    nand_reset();
    memset(&g_nc, 0, sizeof g_nc);
    g_nor_gen = g_nand_gen = 0;
}
