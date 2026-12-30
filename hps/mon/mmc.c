// SPDX-License-Identifier: GPL-3.0-or-later
// The memory card port (MMC001, 0x0C3C8000) and the MultiMediaCard in it (specification 3.1). The platform moves
// its sectors; g_card_sectors 0 is an empty slot. The port's behaviour is from ngfxe's documentation.
//
// The port: COMMAND and ARGUMENT, then CONTROL bit 0 starts; CONTROL bits 2-5 are the command's kind (K_*), bit 1
// stops. Each word of a response waits in ARGUMENT (interrupt 3:9), its end is interrupt 3:8, the end of a block 3:6. A
// block goes through the system DMA channel that BRAIN's DRSR gives request 2, which the driver starts before the
// command.
#include "regs.h"
#include "../common/n6230i_platform.h"

#define CONTROL     0x04u
#define BLOCKSIZE   0x08u
#define DATATIMEOUT 0x10u
#define RESPTIMEOUT 0x14u
#define STATUS      0x18u
#define COMMAND     0x1Cu
#define ARGUMENT    0x20u
#define DATA_PA     0x0C3C8024u
#define R(r)        (*(uint32_t *)(g_regs + R_MMC + (r)))

enum { DATA_RUNS = 4, COMMAND_RUNS = 8, NO_RESPONSE = 0x40, NO_DATA = 0x80, WORD_WAITS = 0x100 };
enum { LINE_DATA = 6, LINE_RESPONSE = 8, LINE_WORD = 9 };
enum { K_NONE, K_STATUS, K_CONDITIONS, K_REGISTER, K_STATUS_BUSY, K_WRITE, K_WRITE_NEXT, K_WRITE_LAST, K_READ,
       K_READ_NEXT, K_READ_LAST };

// ---------------------------------------------------------------- the card

enum { IDLE, READY, IDENT, STANDBY, TRANSFER, SENDING, RECEIVING };
#define E_RANGE     0x80000000u
#define E_ALIGN     0x40000000u
#define E_LENGTH    0x20000000u
#define E_ERROR     0x00080000u
#define E_ILLEGAL   0x00400000u
#define UNIT        512u                // the card's size is a multiple of this many sectors
#define CARD_POLL   (26u * 20u)         // a sector is on its way: look again after 20 us

static uint32_t g_card_sectors;

static struct {
    uint32_t state, address, errors;
    uint32_t at, left;                  // the transfer's next sector, and how many more
    uint32_t preset;                    // command 23's count
} g_c;

// a register's 128 bits as four words, with its checksum (CRC-7 of the first 15 bytes) and end bit
static void sealed(uint32_t *w)
{
    uint32_t crc = 0;

    for (uint32_t i = 0; i < 120; i++) {
        crc = crc << 1 | (w[i / 32u] >> (31u - i % 32u) & 1u);
        if (crc & 0x80u)
            crc ^= 0x89u;
    }
    for (uint32_t i = 0; i < 7; i++) {
        crc <<= 1;
        if (crc & 0x80u)
            crc ^= 0x89u;
    }
    w[3] = (w[3] & ~0xFFu) | crc << 1 | 1u;
}

static void card_id(uint32_t *w)        // maker 0, "MiSTer", revision 1.0, number 1, made 1/2004
{
    w[0] = 'M';
    w[1] = (uint32_t)'i' << 24 | 'S' << 16 | 'T' << 8 | 'e';
    w[2] = (uint32_t)'r' << 24 | 0x10u << 16;
    w[3] = 1u << 16 | 0x17u << 8;
    sealed(w);
}

static void card_data(uint32_t *w)      // specification 3, 20 MHz, reads and writes of 512-byte blocks
{
    uint32_t size = g_card_sectors / UNIT - 1u;     // C_SIZE_MULT 7: units of 512 blocks, 1 GB at most

    w[0] = 2u << 30 | 3u << 26 | 0x0Eu << 16 | 0x2Au;
    w[1] = 0x095u << 20 | 9u << 16 | size >> 2;
    w[2] = (size & 3u) << 30 | 5u << 27 | 5u << 24 | 5u << 21 | 5u << 18 | 7u << 15;
    w[3] = 2u << 26 | 9u << 22;
    sealed(w);
}

static int sector(uint32_t arg, uint32_t *s)
{
    if (arg % 512u)
        g_c.errors |= E_ALIGN;
    else if (arg / 512u >= g_card_sectors)
        g_c.errors |= E_RANGE;
    else {
        *s = arg / 512u;
        return 1;
    }
    return 0;
}

static void transfer(uint32_t arg, uint32_t state, uint32_t blocks)
{
    g_c.preset = 0;
    if (sector(arg, &g_c.at)) {
        g_c.left = blocks;
        g_c.state = state;
    }
}

// a command: the words of its answer, 0 for none
static uint32_t card_command(uint32_t index, uint32_t arg, uint32_t *w)
{
    uint32_t was = g_c.state, mine = arg >> 16 == g_c.address && g_c.address;
    uint32_t blocks = g_c.preset ? g_c.preset : 0xFFFFFFFFu;

    if (!g_card_sectors)
        return 0;
    switch (index) {
    case 0:
        g_c.state = IDLE;
        g_c.address = g_c.errors = g_c.preset = 0;
        return 0;
    case 1:
        if (was > READY)
            break;
        g_c.state = READY;
        w[0] = 0x80FF8000u;
        return 1;
    case 2:
        if (was != READY)
            break;
        g_c.state = IDENT;
        card_id(w);
        return 4;
    case 3:
        if (was != IDENT)
            break;
        g_c.address = arg >> 16;
        g_c.state = STANDBY;
        goto status;
    case 7:
        if (was < STANDBY)
            break;
        g_c.state = mine ? TRANSFER : STANDBY;
        if (!mine)
            return 0;
        goto status;
    case 9: case 10:
        if (was != STANDBY || !mine)
            break;
        (index == 9 ? card_data : card_id)(w);
        return 4;
    case 12:
        if (was != SENDING && was != RECEIVING && was != TRANSFER)
            break;
        g_c.state = TRANSFER;
        goto status;
    case 13:
        if (was < STANDBY || !mine)
            break;
        goto status;
    case 16:
        if (was != TRANSFER)
            break;
        if (arg != 512u)
            g_c.errors |= E_LENGTH;
        goto status;
    case 23:
        if (was != TRANSFER)
            break;
        g_c.preset = arg & 0xFFFFu;
        goto status;
    case 17: case 18: case 24: case 25:
        if (was != TRANSFER)
            break;
        transfer(arg, index < 20 ? SENDING : RECEIVING, index == 17 || index == 24 ? 1u : blocks);
        goto status;
    default:
        break;
    }
    if (was >= STANDBY && !mine && (index == 9 || index == 10 || index == 13))
        return 0;                       // to another card
    g_c.errors |= E_ILLEGAL;
    return 0;
status:
    w[0] = g_c.errors | was << 9 | 0x100u;
    g_c.errors = 0;
    return 1;
}

// the transfer's next sector, from the card to p or back. 1: done; 0: not yet, ask again; -1: there is none
static int card_block(uint32_t state, uint8_t *p, int first)
{
    int r;

    if (g_c.state != state)
        return -1;
    if (g_c.at >= g_card_sectors) {
        g_c.errors |= E_RANGE;
        return -1;
    }
    r = plat_card_io(state == RECEIVING, g_c.at, p, first);
    if (r < 0)
        g_c.errors |= E_ERROR;
    if (r > 0) {
        g_c.at++;
        if (!--g_c.left)
            g_c.state = TRANSFER;
    }
    return r;
}

// ---------------------------------------------------------------- the port

enum { P_IDLE, P_COMMAND, P_WORD, P_NEXT, P_END, P_FROM_CARD, P_DRAIN, P_FILL, P_TO_CARD, P_DATA_END, P_NO_DATA,
       P_BUSY };

static struct {
    uint32_t phase, kind, index, arg, div;
    uint32_t w[4], n, at;
    uint64_t due;
    int asked;                          // the platform for this sector
    uint8_t block[512];
} g_p;

static void wait_for(uint32_t phase, uint64_t due)
{
    g_p.phase = phase;
    g_p.due = due;
}

// after `clocks` of the card's bus (20.58 MHz / div) and `us` microseconds
static void go(uint32_t phase, uint32_t clocks, uint32_t us)
{
    wait_for(phase, g_now + (uint64_t)clocks * g_p.div * 1263u / 1000u + 26u * us + 1u);
}

static uint32_t divisor(void)           // BRAIN's CCR
{
    uint32_t c = get32(R_BRAIN + CCR) & 0x7C0u;

    return c == 0x500u ? 132u : (c & ~0xC0u) == 0x400u ? (c >> 6 & 3u) + 1u : 164u;
}

static uint32_t length(void) { return R(BLOCKSIZE) < 512u ? R(BLOCKSIZE) : 512u; }

static void send(void)
{
    R(STATUS) |= COMMAND_RUNS;
    go(P_COMMAND, g_p.kind == K_NONE ? 48u : 96u, 0);
}

static void data_over(void)             // then the stop command, where the kind has one
{
    R(STATUS) &= ~(uint32_t)DATA_RUNS;
    if (g_p.kind == K_READ_LAST || g_p.kind == K_WRITE_LAST)
        send();
    else
        wait_for(P_IDLE, NEVER);
    icv_raise(3, LINE_DATA);
}

static void word_there(void)
{
    R(ARGUMENT) = g_p.w[g_p.at];
    R(STATUS) |= WORD_WAITS;
    if (g_p.at + 1u < g_p.n)
        wait_for(P_WORD, NEVER);
    else
        go(P_END, 8, 0);
    icv_raise(3, LINE_WORD);
}

// the block to or from the phone's memory, once both the port and a channel are ready
void mmc_moves(void)
{
    uint32_t ch, n = length(), src, dst, at, step, size;
    uint8_t *p;

    if (g_p.phase != P_DRAIN && g_p.phase != P_FILL)
        return;
    for (ch = 0; ch < 8; ch++)
        if ((get32(R_BRAIN + DRSR) >> 4 * ch & 0xFu) == 2u && (sdma_reg(ch, SDMA_CONTROL) & SDMA_START))
            break;
    if (ch == 8)
        return;
    src = sdma_reg(ch, SDMA_FROM);
    dst = sdma_reg(ch, SDMA_TO);
    if (sdma_pa(g_p.phase == P_DRAIN ? src : dst) != DATA_PA || sdma_reg(ch, SDMA_COUNT) + 1u != n)
        return;
    at = g_p.phase == P_DRAIN ? dst : src;
    step = sdma_reg(ch, g_p.phase == P_DRAIN ? SDMA_TO_STEP : SDMA_FROM_STEP);
    size = sdma_reg(ch, g_p.phase == P_DRAIN ? SDMA_TO_SIZE : SDMA_FROM_SIZE) / 8u;
    p = size && step == size ? plat_ram(sdma_pa(at), n) : 0;
    if (p && g_p.phase == P_DRAIN)
        memcpy(p, g_p.block, n);
    else if (p)
        memcpy(g_p.block, p, n);
    else
        mlog("MMC: a block at %x, step %u, not moved", at, step);
    sdma_done(ch, g_p.phase == P_DRAIN ? SDMA_TO : SDMA_FROM, at + n);
    if (g_p.phase == P_DRAIN)
        go(P_DATA_END, 8, 0);
    else if (!p)
        go(P_NO_DATA, 8, 0);            // never the block of an earlier transfer
    else
        go(P_TO_CARD, n * 8u + 26u, 250);
}

uint32_t mmc_read(uint32_t off, unsigned size)
{
    uint32_t v = R(off & 0xFCu) >> 8u * (off & 3u);

    if ((off & ~3u) == ARGUMENT) {
        R(STATUS) &= ~(uint32_t)WORD_WAITS;
        if (g_p.phase == P_WORD) {
            g_p.at++;
            go(P_NEXT, 32, 0);
        }
    }
    return size == 4 ? v : v & ((1u << 8u * size) - 1u);
}

void mmc_write(uint32_t off)
{
    uint32_t v = R(CONTROL);

    if (off != CONTROL)
        return;
    R(CONTROL) &= ~1u;
    g_p.asked = 0;
    if (v & 2u) {
        wait_for(P_IDLE, NEVER);
        R(STATUS) &= ~(uint32_t)(COMMAND_RUNS | DATA_RUNS | WORD_WAITS);
    }
    if (!(v & 1u))
        return;
    // The phone does not wait for command 0 to be out; a card that missed it would answer nothing after that
    if (g_p.phase == P_COMMAND)
        card_command(g_p.index, g_p.arg, g_p.w);
    g_p.kind = v >> 2 & 0xFu;
    g_p.index = R(COMMAND) & 0x3Fu;
    g_p.arg = R(ARGUMENT);
    g_p.div = divisor();
    R(STATUS) = (g_p.kind >= K_STATUS_BUSY && g_p.kind <= K_READ_LAST ? DATA_RUNS : 0)
              | (g_p.kind == K_WRITE_LAST || g_p.kind == K_READ_LAST ? COMMAND_RUNS : 0);
    if (g_p.kind == K_WRITE_NEXT || g_p.kind == K_WRITE_LAST) {
        wait_for(P_FILL, NEVER);
        mmc_moves();
    } else if (g_p.kind == K_READ_NEXT || g_p.kind == K_READ_LAST) {
        go(P_FROM_CARD, length() * 8u + 18u, 100);
    } else {
        send();
    }
}

void mmc_run(void)
{
    int r;

    if (g_now < g_p.due)
        return;
    switch (g_p.phase) {
    case P_COMMAND:
        g_p.at = 0;
        g_p.n = card_command(g_p.index, g_p.arg, g_p.w);
        if (g_p.kind == K_NONE) {
            R(STATUS) &= ~(uint32_t)COMMAND_RUNS;
            wait_for(P_IDLE, NEVER);
            icv_raise(3, LINE_RESPONSE);
        } else if (g_p.n) {
            word_there();
        } else {
            R(STATUS) |= NO_RESPONSE;
            go(P_END, R(RESPTIMEOUT) > 48u ? (R(RESPTIMEOUT) - 48u) & 0xFFFFu : 0, 0);
        }
        break;
    case P_NEXT:
        word_there();
        break;
    case P_END:
        R(STATUS) &= ~(uint32_t)(g_p.n ? COMMAND_RUNS : COMMAND_RUNS | DATA_RUNS);
        if (g_p.n)                      // the response's index; the operating conditions and registers have none
            R(COMMAND) = g_p.kind == K_CONDITIONS || g_p.kind == K_REGISTER ? 0x3Fu : g_p.index;
        if (g_p.n && g_p.kind == K_READ)
            go(P_FROM_CARD, length() * 8u + 18u, 100);
        else if (g_p.n && g_p.kind == K_WRITE)
            wait_for(P_FILL, NEVER);
        else if (g_p.n && g_p.kind == K_STATUS_BUSY)
            go(P_BUSY, 8, 0);
        else
            wait_for(P_IDLE, NEVER);
        icv_raise(3, LINE_RESPONSE);
        mmc_moves();
        break;
    case P_FROM_CARD: case P_TO_CARD:
        r = length() == 512u ? card_block(g_p.phase == P_FROM_CARD ? SENDING : RECEIVING, g_p.block, !g_p.asked) : -1;
        g_p.asked = !r;
        if (!r) {
            wait_for(g_p.phase, g_now + CARD_POLL);
        } else if (r < 0) {
            go(P_NO_DATA, R(DATATIMEOUT) & 0xFFFFFFu, 0);
        } else if (g_p.phase == P_TO_CARD) {
            data_over();
        } else {
            wait_for(P_DRAIN, NEVER);
            mmc_moves();
        }
        break;
    case P_NO_DATA:
        R(STATUS) |= NO_DATA;           // falls through
    case P_DATA_END: case P_BUSY:
        data_over();
        break;
    default:
        g_p.due = NEVER;
    }
}

uint64_t mmc_next(void) { return g_p.due; }

void mmc_init(void)
{
    memset(&g_c, 0, sizeof g_c);
    memset(&g_p, 0, sizeof g_p);
    g_card_sectors = plat_card() & ~(UNIT - 1u);
    wait_for(P_IDLE, NEVER);
}
