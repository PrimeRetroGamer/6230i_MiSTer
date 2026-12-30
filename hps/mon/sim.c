// SPDX-License-Identifier: GPL-3.0-or-later
// The SIM reader (SIMIF, 0x0C348800) and a test SIM card.
//
// The reader's registers (names and behaviour from ngfxe's documentation):
//   +00 GISR   status, write 1 to clear: bit 2 more to send, bit 3 all sent, bit 4 enough received. Its interrupt is a
//              level, CTSI bank 0 bit 2 (a fast interrupt)
//   +02 SER    bits 0-1: 372, 64, 32 or 16 card clocks a bit
//   +06 RAMCR  bit 0 send, bit 1 receive; bits 3-5 empty the 32-byte buffer
//   +08 ICVR   arms one "ICVR + 1 bytes received" interrupt; without it, one at half full
//   +0C RAMPBR the data. +12/+14 set and clear a control word whose bit 11 says the last bytes to send are queued
// Power is the UEM's register 8 bit 3, the clock CTSI +0x30 bit 9.
//
// The card is a 2G SIM (GSM 11.11, T=0) with the PIN off, on the test network 001/01: nobody's subscriber data. Its
// files stand in g_sim, which the controller keeps on the card (saves/6230i/sim.raw): a name, then the
// files, found by their place.
#include "regs.h"
#include "../common/n6230i_platform.h"

#define R_SIMIF     0x48800u
enum { GISR = 0x00, SER = 0x02, DMAICVR = 0x04, RAMCR = 0x06, ICVR = 0x08, RAMPBR = 0x0C, WRITE_AT = 0x0E,
       READ_AT = 0x10, CONTROL_SET = 0x12, CONTROL_CLEAR = 0x14 };

// ---------------------------------------------------------------- the card

#define MF          0x3F00u
#define TELECOM     0x7F10u
#define GSM         0x7F20u

// GSM 11.11 9.2, 11.14
enum { TERMINAL_PROFILE = 0x10, TERMINAL_RESPONSE = 0x14, VERIFY_CHV = 0x20, CHANGE_CHV = 0x24, DISABLE_CHV = 0x26,
       ENABLE_CHV = 0x28, UNBLOCK_CHV = 0x2C, INCREASE = 0x32, RUN_GSM = 0x88, SEEK = 0xA2, SELECT = 0xA4,
       READ_BINARY = 0xB0, READ_RECORD = 0xB2, GET_RESPONSE = 0xC0, ENVELOPE = 0xC2, UPDATE_BINARY = 0xD6,
       UPDATE_RECORD = 0xDC, STATUS = 0xF2, SLEEP = 0xFA };
enum { DONE = 0x9000, WRONG_LENGTH = 0x6700, NO_COMMAND = 0x6D00, NO_CLASS = 0x6E00, NO_FILE_SELECTED = 0x9400,
       NO_RECORD = 0x9402, NOT_FOUND = 0x9404, WRONG_KIND = 0x9408, ANSWER_WAITS = 0x9F00 };     // + its length

static uint32_t g_used;                 // of g_sim: the files' contents, one after another
static int g_fill;                      // no card kept from before: make a new one
uint32_t g_sim_gen;
static struct file {
    uint16_t df, id, at;
    uint8_t recs, size, kind;           // kind 0: transparent, `size` bytes; 1: `recs` records of `size`
} g_file[24];
static uint32_t g_files;

static void file(uint16_t df, uint16_t id, unsigned recs, unsigned size, const char *head, unsigned nhead)
{
    struct file *f = &g_file[g_files++];
    unsigned r, i;

    f->df = df;
    f->id = id;
    f->at = (uint16_t)g_used;
    f->recs = (uint8_t)(recs ? recs : 1);
    f->size = (uint8_t)size;
    f->kind = recs != 0;
    for (r = 0; r < f->recs; r++)
        for (i = 0; i < size && g_used < PL_SIM_SIZE; i++, g_used++)
            if (g_fill)
                g_sim[g_used] = i < nhead ? (uint8_t)head[i] : 0xFF;
}
#define EF(df, id, bytes)               file(df, id, 0, sizeof bytes - 1, bytes, sizeof bytes - 1)
#define EF_PAD(df, id, size, bytes)     file(df, id, 0, size, bytes, sizeof bytes - 1)
#define RECORDS(df, id, n, size, head)  file(df, id, n, size, head, sizeof head - 1)

static void card_make(void)
{
    static const char NAME[] = "6230iSIM1";      // a file below that comes, goes or grows would misread saved cards

    g_fill = 0;
    for (g_used = 0; g_used < sizeof NAME - 1; g_used++)
        g_fill |= g_sim[g_used] != (uint8_t)NAME[g_used];
    for (uint32_t i = 0; g_fill && i < g_used; i++)
        g_sim[i] = (uint8_t)NAME[i];
    g_files = 0;
    EF(MF, 0x2FE2, "\x98\x10\x00\x10\x32\x54\x76\x98\x10\xf0");         // the card's number
    RECORDS(TELECOM, 0x6F3A, 10, 28, "");                               // phone book
    RECORDS(TELECOM, 0x6F3C, 10, 176, "\0");                            // messages, all free
    RECORDS(TELECOM, 0x6F40, 1, 28, "");                                // own number
    // Message settings: only the message centre, 100 as in net.c. Without one, the phone refuses Java programs that
    // wait for a text message ("Invalid application").
    RECORDS(TELECOM, 0x6F42, 1, 40, "\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xfd"
            "\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x03\x81\x01\xf0");
    EF(TELECOM, 0x6F43, "\xff\xff");
    EF(GSM, 0x6F05, "\x01\xff\xff\xff");                                // language: English
    EF(GSM, 0x6F07, "\x08\x09\x10\x10\x10\x32\x54\x76\x98");            // IMSI 001010123456789
    EF_PAD(GSM, 0x6F20, 9, "\xff\xff\xff\xff\xff\xff\xff\xff\x07");
    EF_PAD(GSM, 0x6F30, 24, "");                                        // preferred networks
    EF(GSM, 0x6F31, "\x0a");
    EF(GSM, 0x6F38, "\xcf\x30\xc3\x00\x03");                            // services: 1 2 4 7 9 12 17
    EF_PAD(GSM, 0x6F46, 17, "\x01");                                    // its name: none, the network tells it (net.c)
    EF_PAD(GSM, 0x6F74, 16, "");
    EF(GSM, 0x6F78, "\0\x01");
    EF_PAD(GSM, 0x6F7B, 12, "");                                        // forbidden networks
    EF(GSM, 0x6F7E, "\xff\xff\xff\xff\x00\xf1\x10\x00\x00\xff\x01");    // last location: not updated
    EF(GSM, 0x6FAD, "\0\0\0\x02");
    EF(GSM, 0x6FAE, "\x02");                                            // phase 2, no SIM toolkit
    EF(GSM, 0x6FB7, "\x11\xf2\xff");                                    // emergency number 112
    g_sim_gen = 0;
    if (g_fill) {
        plat_flash_changed(g_sim, g_used);
        g_sim_gen++;
    }
}

static struct {
    uint32_t df;
    struct file *ef;
    int rec;                            // -1: none yet
    uint8_t hdr[5], buf[256], answer[24];
    uint32_t nhdr, nbuf, nanswer;
} g_chip;

static void card_reset(void)
{
    g_chip.df = MF;
    g_chip.ef = 0;
    g_chip.rec = -1;
    g_chip.nhdr = g_chip.nbuf = g_chip.nanswer = 0;
}

static void directory(void)             // the answer to a directory's SELECT, and to STATUS
{
    uint32_t f = g_chip.df, n = 0;
    // 0xB9: the PIN is off, 1.8 V and 3 V work, the clock may stop, low preferred
    const uint8_t a[22] = { 0, 0, 0x10, 0, (uint8_t)(f >> 8), (uint8_t)f, f == MF ? 1 : 2, 0, 0, 0, 0, 0, 9, 0xB9,
                            f == MF ? 2 : 0, 0, 4, 0, 0x83, 0x8A, 0x83, 0x8A };

    for (uint32_t i = 0; i < sizeof a; i++)
        g_chip.answer[i] = a[i];
    for (uint32_t i = 0; i < g_files; i++)
        n += g_file[i].df == f;
    g_chip.answer[15] = (uint8_t)n;
    g_chip.nanswer = sizeof a;
}

static uint32_t select_file(uint32_t id)
{
    if (id == MF || id == TELECOM || id == GSM) {
        g_chip.df = id;
        g_chip.ef = 0;
        g_chip.rec = -1;
        directory();
        return ANSWER_WAITS | g_chip.nanswer;
    }
    for (uint32_t i = 0; i < g_files; i++) {
        struct file *f = &g_file[i];
        uint32_t size = (uint32_t)f->recs * f->size;

        if (f->df != g_chip.df || f->id != id)
            continue;
        const uint8_t a[15] = { 0, 0, (uint8_t)(size >> 8), (uint8_t)size, (uint8_t)(id >> 8), (uint8_t)id, 4, 0, 0x11,
                                0, 0x44, 1, 2, f->kind, f->kind ? f->size : 0 };
        for (uint32_t k = 0; k < sizeof a; k++)
            g_chip.answer[k] = a[k];
        g_chip.nanswer = sizeof a;
        g_chip.ef = f;
        g_chip.rec = -1;
        return ANSWER_WAITS | sizeof a;
    }
    return NOT_FOUND;
}

static int from_phone(uint32_t ins)     // the commands that bring data
{
    switch (ins) {
    case SELECT: case UPDATE_BINARY: case UPDATE_RECORD: case SEEK: case INCREASE: case RUN_GSM:
    case VERIFY_CHV: case CHANGE_CHV: case DISABLE_CHV: case ENABLE_CHV: case UNBLOCK_CHV:
    case TERMINAL_PROFILE: case ENVELOPE: case TERMINAL_RESPONSE: return 1;
    default: return 0;
    }
}

static uint32_t give(const uint8_t **out, uint32_t *nout, uint32_t n)
{
    if (!n)
        n = 256;
    if (n > g_chip.nanswer)
        return WRONG_LENGTH | g_chip.nanswer;
    *out = g_chip.answer;
    *nout = n;
    return DONE;
}

// one whole command: h its header, d its data; returns the status, and what goes before it in *out
static uint32_t command(const uint8_t *h, const uint8_t *d, uint32_t nd, const uint8_t **out, uint32_t *nout)
{
    uint32_t ins = h[1], p1 = h[2], p2 = h[3], n = h[4], at = 0, size;
    struct file *f = g_chip.ef;
    int i = 0;

    if (h[0] != 0xA0)
        return NO_CLASS;
    switch (ins) {
    case SELECT:
        return select_file((uint32_t)d[0] << 8 | d[1]);
    case RUN_GSM:                       // a fixed answer
        for (i = 0; i < 12; i++)
            g_chip.answer[i] = 0x5A;
        g_chip.nanswer = 12;
        return ANSWER_WAITS | 12u;
    case STATUS:
        directory();                    // falls through
    case GET_RESPONSE:
        return give(out, nout, n);
    case READ_BINARY: case UPDATE_BINARY: case READ_RECORD: case UPDATE_RECORD: case SEEK: case INCREASE:
        break;
    default:                            // the PIN commands (it is off) and SLEEP; the rest does not exist
        return from_phone(ins) || ins == SLEEP ? DONE : NO_COMMAND;
    }
    if (!f)
        return NO_FILE_SELECTED;
    if (!f->kind != (ins == READ_BINARY || ins == UPDATE_BINARY))
        return WRONG_KIND;
    if (ins == SEEK) {
        for (i = 0; i < f->recs; i++) {
            const uint8_t *r = g_sim + f->at + (uint32_t)i * f->size;
            uint32_t k = 0;

            while (k < nd && k < f->size && r[k] == d[k])
                k++;
            if (k < nd)
                continue;
            g_chip.rec = i;
            g_chip.answer[0] = (uint8_t)(i + 1);
            g_chip.nanswer = 1;
            return p2 & 0x10u ? (ANSWER_WAITS | 1u) : DONE;
        }
        return NOT_FOUND;
    }
    if (f->kind) {
        switch (p2 & 7u) {
        case 4:  i = p1 ? (int)p1 - 1 : g_chip.rec; break;
        case 2:  i = g_chip.rec + 1; break;
        case 3:  i = g_chip.rec < 0 ? f->recs - 1 : g_chip.rec - 1; break;
        default: i = -1; break;
        }
        if (i < 0 || i >= f->recs)
            return NO_RECORD;
        if (p2 != 4)
            g_chip.rec = i;
    } else {
        at = p1 << 8 | p2;
    }
    size = ins == UPDATE_BINARY || ins == UPDATE_RECORD || ins == INCREASE ? nd : n ? n : 256;
    if (at + size > f->size)
        return WRONG_LENGTH;
    uint8_t *p = g_sim + f->at + (uint32_t)i * f->size + at;
    if (ins == UPDATE_BINARY || ins == UPDATE_RECORD) {
        for (uint32_t k = 0; k < size; k++)
            p[k] = d[k];
        plat_flash_changed(p, size);
        g_sim_gen++;
        return DONE;
    }
    *out = p;
    *nout = size;
    return DONE;
}

// ---------------------------------------------------------------- the reader

#define EMPTY       0x38u               // RAMCR
enum { SENT_SOME = 4, SENT_ALL = 8, RECEIVED = 0x10, LAST = 0x800, ROOM = 32 };

static struct {
    uint32_t status, mode;
    int armed, owed, low, live, powered;
    uint8_t fifo[256];                  // the buffer (more than ROOM only if the phone overruns it)
    uint32_t nfifo;
    uint8_t coming[300];                // on its way from the card
    uint32_t ncoming, at_coming;
    uint32_t count_in, count_out;       // the two buffer addresses
    uint64_t tx_at, rx_at;
} g_s;

static uint32_t clocks(uint32_t n)      // card clocks in 26 MHz ticks: 1.083 or 3.25 MHz
{
    uint32_t div = get16(R_CTSI + 0x2C);

    return n * ((div & 3u) && !(div & 0xCu) ? 24u : 8u);
}

static uint32_t bits(uint32_t n)
{
    static const uint16_t per[4] = { 372, 64, 32, 16 };

    return clocks(n * per[get16(R_SIMIF + SER) & 3u]);
}

static void sim_raise(uint32_t b)
{
    g_s.status |= b;
    ctsi_level(0, 2, g_s.status != 0);
}

uint32_t sim_status(void) { return g_s.status; }

static void start(void)
{
    if ((g_s.mode & 1u) && g_s.nfifo && g_s.tx_at == NEVER)
        g_s.tx_at = g_now + bits(12);
}

static uint8_t pop(void)
{
    uint8_t b = g_s.fifo[0];

    g_s.nfifo--;
    for (uint32_t i = 0; i < g_s.nfifo; i++)
        g_s.fifo[i] = g_s.fifo[i + 1];
    g_s.count_out++;
    return b;
}

static void push(uint32_t b)
{
    if (g_s.nfifo < sizeof g_s.fifo)
        g_s.fifo[g_s.nfifo++] = (uint8_t)b;
    g_s.count_in++;
}

static uint32_t enough(void) { return g_s.armed ? get16(R_SIMIF + ICVR) + 1u : ROOM / 2u; }

static void check(void)
{
    if ((g_s.mode & 2u) && g_s.nfifo >= enough()) {
        g_s.armed = 0;
        sim_raise(RECEIVED);
    }
}

static void coming(uint32_t b)
{
    if (g_s.ncoming < sizeof g_s.coming)
        g_s.coming[g_s.ncoming++] = (uint8_t)b;
}

// one character reaches the card; 1 when it answers
static int card_take(uint8_t b)
{
    const uint8_t *out = 0;
    uint32_t nout = 0, st;

    if (g_chip.nhdr < 5) {
        g_chip.hdr[g_chip.nhdr++] = b;
        if (g_chip.nhdr < 5)
            return 0;
        g_chip.nbuf = 0;
        if (g_chip.hdr[0] == 0xA0 && from_phone(g_chip.hdr[1]) && g_chip.hdr[4]) {
            coming(g_chip.hdr[1]);      // go on: the data
            return 1;
        }
    } else {
        g_chip.buf[g_chip.nbuf++] = b;
        if (g_chip.nbuf < g_chip.hdr[4])
            return 0;
    }
    st = command(g_chip.hdr, g_chip.buf, g_chip.nbuf, &out, &nout);
    if (nout)
        coming(g_chip.hdr[1]);
    for (uint32_t i = 0; i < nout; i++)
        coming(out[i]);
    coming(st >> 8);
    coming(st & 0xFFu);
    g_chip.nhdr = g_chip.nbuf = 0;
    return 1;
}

static void sent_one(void)
{
    uint64_t at = g_s.tx_at;
    int last = (get16(R_SIMIF + CONTROL_SET) & LAST) != 0, answer;

    g_s.tx_at = NEVER;
    if (!(g_s.mode & 1u) || !g_s.nfifo)
        return;
    if (g_s.at_coming == g_s.ncoming)
        g_s.at_coming = g_s.ncoming = 0;
    answer = card_take(pop());
    if (g_s.nfifo) {
        g_s.tx_at = at + bits(12);
        if (g_s.nfifo <= ROOM / 2u && !last && !g_s.low) {
            g_s.low = 1;
            sim_raise(SENT_SOME);
        }
    } else {
        g_s.owed = !last;
        sim_raise(last ? SENT_ALL : SENT_SOME);
    }
    if (answer)
        g_s.rx_at = at + bits(16);
}

// Once for each filling: the phone takes a second interrupt for the end of the answer, and sends its next command into
// the rest of it
static void got_one(void)
{
    push(g_s.coming[g_s.at_coming++]);
    g_s.rx_at = g_s.at_coming < g_s.ncoming ? g_now + bits(12) : NEVER;     // never two at once, however late
    if (g_s.nfifo == enough())
        check();
}

void sim_run(void)
{
    static const uint8_t atr[5] = { 0x3B, 0x22, 0x00, 0x14, 0x50 };  // direct convention, T=0, no programming voltage
    int power = (uem_reg(8) & 8u) != 0, live = power && (get16(R_CTSI + 0x30) & 0x200u);

    if (!power && g_s.powered) {
        g_s.powered = 0;
        g_s.at_coming = g_s.ncoming = 0;
        g_s.rx_at = NEVER;
    } else if (live && !g_s.powered) {
        g_s.powered = 1;
        card_reset();
        g_s.at_coming = g_s.ncoming = 0;
        for (unsigned i = 0; i < sizeof atr; i++)
            coming(atr[i]);
        g_s.rx_at = g_now + clocks(2000);
    }
    if (live && !g_s.live)
        start();
    g_s.live = live;
    while (live && (g_s.tx_at <= g_now || g_s.rx_at <= g_now)) {
        if (g_s.tx_at <= g_s.rx_at)
            sent_one();
        else if (!(g_s.mode & 2u))      // the phone is not listening yet
            g_s.rx_at = g_now + bits(1);
        else
            got_one();
    }
}

uint64_t sim_next(void) { return !g_s.live ? NEVER : g_s.tx_at < g_s.rx_at ? g_s.tx_at : g_s.rx_at; }

uint32_t sim_read(uint32_t off)
{
    switch (off) {
    case GISR: return g_s.status;
    case RAMPBR: return (g_s.mode & 2u) && g_s.nfifo ? pop() : 0;
    case WRITE_AT: return (g_s.mode & 2u ? g_s.count_in : g_s.count_out) % ROOM;
    case READ_AT: return (g_s.mode & 2u ? g_s.count_out : g_s.count_in) % ROOM;
    case CONTROL_CLEAR: return ~get16(R_SIMIF + CONTROL_SET) & 0xFFFFu;
    default: return get16(R_SIMIF + (off & ~1u));
    }
}

static void store(uint32_t off, uint32_t v) { *(uint16_t *)(g_regs + R_SIMIF + (off & ~1u)) = (uint16_t)v; }

void sim_write(uint32_t off, uint32_t v)
{
    if (off == GISR) {
        g_s.status &= ~v;
        ctsi_level(0, 2, g_s.status != 0);
        return;
    }
    if (off == CONTROL_SET || off == CONTROL_CLEAR) {
        v = off == CONTROL_SET ? get16(R_SIMIF + CONTROL_SET) | v : get16(R_SIMIF + CONTROL_SET) & ~v;
        store(CONTROL_SET, v);
        if ((v & LAST) && g_s.owed && (g_s.mode & 1u) && !g_s.nfifo) {
            g_s.owed = 0;
            sim_raise(SENT_ALL);
        }
        return;
    }
    store(off, off == RAMCR ? v & ~EMPTY : v);
    if (off == RAMCR) {
        if (v & EMPTY) {
            g_s.nfifo = g_s.count_in = g_s.count_out = 0;
            g_s.owed = 0;
            g_s.tx_at = NEVER;
        }
        g_s.mode = v & 2u ? 2u : v & 1u;
        start();
        check();
    } else if (off == ICVR) {
        g_s.armed = 1;
        check();
    } else if (off == RAMPBR && g_s.mode != 2u) {
        push(v & 0xFFu);
        g_s.low = g_s.owed = 0;
        start();
    }
}

void sim_init(void)
{
    card_make();
    card_reset();
    g_s.status = g_s.mode = 0;
    g_s.armed = g_s.owed = g_s.low = g_s.live = g_s.powered = 0;
    g_s.nfifo = g_s.ncoming = g_s.at_coming = g_s.count_in = g_s.count_out = 0;
    g_s.tx_at = g_s.rx_at = NEVER;
    store(DMAICVR, 0xF);                // the registers after a reset, as documented
    store(ICVR, 0xF);
    store(CONTROL_SET, 0xF9E8);
}
