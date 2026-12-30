// SPDX-License-Identifier: GPL-3.0-or-later
// Saving what the phone changes: its flashes and SIM, its clock, and that it was sent the Internet settings.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "ctl.h"
#include "nand_store.h"

enum { NOR, NAND, SIM, FLASHES };
static struct flash {
    const char *path;
    uint32_t pa, size, gen_pa;
    uint32_t saved, seen;               // the change count last saved, and last looked at
    uint64_t since, changed;            // when it was first and last seen to move on
    uint64_t retry;                     // no live save before this, after one failed
} g_flash[FLASHES] = {
    [NOR] = { SAVES "/flash.raw", PL_NOR_BASE + PL_NOR_DATA, PL_NOR_DATA_SIZE, ST(nor_gen), 0, 0, 0, 0, 0 },
    [NAND] = { SAVES "/nand.raw", PL_NAND_BASE, PL_NAND_SIZE, ST(nand_gen), 0, 0, 0, 0, 0 },
    [SIM] = { SAVES "/sim.raw", PL_SIM_BASE, PL_SIM_SIZE, ST(sim_gen), 0, 0, 0, 0, 0 },
};

uint8_t g_buf[PL_NOR_SIZE] __attribute__((aligned(8)));

static void saves_dir(void)
{
    mkdir("/media/fat/saves", 0755);
    mkdir(SAVES, 0755);
}

// a whole file of exactly n bytes into g_buf
int read_whole(const char *path, uint32_t n)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return errno == ENOENT ? FILE_NONE : -1;
    int wrong = fread(g_buf, 1, n, f) != n || fgetc(f) != EOF, failed = ferror(f);
    fclose(f);
    return failed ? -1 : wrong ? FILE_DAMAGED : FILE_READ;
}

static struct { const struct flash *s; uint32_t gen; int live; } g_read;   // the flash being saved

static int settled(void)                // 1: what was read is one moment's picture
{
    if (g_read.live)
        usleep(30000);                  // the monitor publishes the count every 10 ms
    return !g_read.live || mrd(g_read.s->gen_pa) == g_read.gen;
}

static void read_block(unsigned block, void *data)
{
    ddr_read(data, PL_NAND_BASE + block * PL_NAND_BLOCK, PL_NAND_BLOCK);
}

static int save_nand(struct flash *s)   // as save()
{
    int n = nand_commit(s->path, g_win + (PL_NAND_DIRTY - MON_WIN_PA), read_block, settled);

    if (n < 0 && errno == EAGAIN)
        return 0;
    if (n < 0) {
        int why = errno;

        say("save: %s: %s", s->path, strerror(why));
        errno = why;
        return -1;
    }
    s->saved = g_read.gen;
    say("save: %s, %d blocks", s->path, n);
    return 1;
}

// Saves one flash if the phone changed it. A new file replaces the old one only once it is on the card. Returns 1 when
// saved, 0 when there was nothing to save or (live) the phone wrote again meanwhile, -1 on a failure
static int save(struct flash *s, int live)
{
    char tmp[96];
    uint32_t gen = mrd(s->gen_pa);
    int why = 0;                        // the first failure's errno

    if (gen == s->saved)
        return 0;
    __sync_synchronize();
    g_read.s = s;
    g_read.gen = gen;
    g_read.live = live;
    saves_dir();
    if (s == &g_flash[NAND])
        return save_nand(s);
    ddr_read(g_buf, s->pa, s->size);
    if (!settled())
        return 0;                       // the next round
    snprintf(tmp, sizeof tmp, "%s.tmp", s->path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        why = errno;
        say("save: %s: %s", tmp, strerror(why));
        errno = why;
        return -1;
    }
    for (uint32_t at = 0; at < s->size && !why;) {
        ssize_t n = write(fd, g_buf + at, s->size - at);
        if (n > 0)
            at += (uint32_t)n;
        else if (!n || errno != EINTR)
            why = n ? errno : EIO;
    }
    if (fsync(fd) && !why)
        why = errno;
    if (close(fd) && !why)
        why = errno;
    if (!why && replace_file(tmp, s->path))
        why = errno;
    if (why) {
        say("save: %s: %s", s->path, strerror(why));
        unlink(tmp);
        errno = why;
        return -1;
    }
    s->saved = gen;
    say("save: %s", s->path);
    return 1;
}

// ---- the phone's clock: it goes on while the phone is off

// A MiSTer without a clock of its own starts years back, until the network gives it the time. A phone started then
// goes on from the saved count, and the file stays as it is: the next start with the right time counts from it. Unless
// the user sets the phone's clock in such a run.
#define TIME_KNOWN      1767225600u     // 2026
static uint32_t g_clock_off, g_clock_regs;      // as saved: the count less the MiSTer's time, and the registers
static int g_clock_keep;                // the file's time stays; g_clock_off is then the count less mono_ms's seconds
static uint32_t g_clock_count, g_clock_then;    // that time: the count, and the MiSTer's time it was saved at

void clock_load(void)
{
    uint32_t now = (uint32_t)time(NULL), count = 0, regs = CLOCK_REGS_LOST, then = now;

    replace_finish(F_CLOCK);
    FILE *f = fopen(F_CLOCK, "r");

    if (f) {
        if (fscanf(f, "%u %x %u", &count, &regs, &then) != 3) {
            count = 0;
            regs = CLOCK_REGS_LOST;
            then = now;
        }
        fclose(f);
    }
    g_clock_keep = now < TIME_KNOWN && then >= TIME_KNOWN;
    if (now > then && then >= TIME_KNOWN)
        count = (count + (now - then) % CLOCK_PERIOD) % CLOCK_PERIOD;
    mwr(ST(clock), count);
    mwr(ST(clock_regs), regs);
    mwr(ST(clock_now), count);
    mwr(ST(clock_regs_now), regs);
    g_clock_off = g_clock_keep ?
                  (count + CLOCK_PERIOD - (uint32_t)(mono_ms() / 1000u) % CLOCK_PERIOD) % CLOCK_PERIOD : 0;
    g_clock_regs = g_clock_keep ? regs : 0;     // 0: saved anew
    g_clock_count = count;
    g_clock_then = then;
}

static int clock_write(uint32_t count, uint32_t regs, uint32_t then)
{
    FILE *f = fopen(F_CLOCK ".new", "w");

    if (!f)
        return 0;
    int bad = fprintf(f, "%u %x %u\n", count, regs, then) < 0 || fflush(f) || fsync(fileno(f));
    return !fclose(f) && !bad && !replace_file(F_CLOCK ".new", F_CLOCK);
}

// the phone's clock, and the MiSTer's at that moment
static struct { uint32_t count, regs, now, mono; } g_clock_seen;

void clock_read(void)
{
    g_clock_seen.count = mrd(ST(clock_now));
    g_clock_seen.regs = mrd(ST(clock_regs_now));
    g_clock_seen.now = (uint32_t)time(NULL);
    g_clock_seen.mono = (uint32_t)(mono_ms() / 1000u);
}

// Only a change counts: set by hand, or the MiSTer's time was. The phone moves whole days from its clock into its
// flash: a power cut between the two saves would lose those. So the clock is saved right after the flashes; while the
// phone runs only once the change was there at an earlier look too, as the flash may follow it by a second
static void clock_save(int live, int waiting)
{
    static int noticed;
    uint32_t now = g_clock_seen.now, count = g_clock_seen.count, regs = g_clock_seen.regs;
    uint32_t off = (count + CLOCK_PERIOD - now % CLOCK_PERIOD) % CLOCK_PERIOD;
    uint32_t moved = (off + CLOCK_PERIOD - g_clock_off + 2u) % CLOCK_PERIOD;

    if (regs & 0x8000u)                 // being set
        return;
    if (g_clock_keep) {                 // was it set? The start takes a few seconds before the count goes on
        uint32_t still = (count + CLOCK_PERIOD - g_clock_seen.mono % CLOCK_PERIOD) % CLOCK_PERIOD;

        if ((still + CLOCK_PERIOD - g_clock_off + 20u) % CLOCK_PERIOD <= 40u) {
            if (regs != g_clock_regs && clock_write(g_clock_count, regs, g_clock_then))     // the alarm alone
                g_clock_regs = regs;
            return;
        }
        g_clock_keep = 0;
    }
    int before = noticed;
    noticed = regs != g_clock_regs || moved > 4u;
    if (!noticed || (live && (!before || waiting)) || !clock_write(count, regs, now))
        return;
    noticed = 0;
    g_clock_off = off;
    g_clock_regs = regs;
}

// while the phone runs: once it has left a flash alone for 2 s, or has gone on changing it for 30
void autosave(void)
{
    static uint64_t clock_at;
    uint64_t t = mono_ms();
    int waiting = 0;

    for (int i = 0; i < FLASHES; i++) {
        struct flash *s = &g_flash[i];
        uint32_t gen = mrd(s->gen_pa);

        if (gen != s->seen) {
            if (s->seen == s->saved)
                s->since = t;
            s->seen = gen;
            s->changed = t;
        }
        if (gen != s->saved && t >= s->retry && (t - s->changed >= 2000u || t - s->since >= 30000u)) {
            if (save(s, 1) < 0) {
                osd("info 6000", errno == ENOSPC ? "Can't save.\nMiSTer's SD card is full." :
                                                   "Can't save.\nLog: " F_LOG);
                s->retry = mono_ms() + 30000u;
            }
        }
        waiting |= gen != s->saved;
    }
    if (t >= clock_at) {
        clock_at = t + 2000u;
        clock_read();
        clock_save(1, waiting);
    }
}

// from a stopped phone: 0 when everything is on the card
int save_all(void)
{
    int bad = 0;
    for (int i = 0; i < FLASHES; i++)
        bad |= save(&g_flash[i], 0) < 0;
    if (!bad && g_clock_seen.now)       // 0: never read, this controller has not run the phone
        clock_save(0, 0);
    return bad;
}

// ---- the Internet settings: the network sends them to a new phone once

static int g_settings_noted;

void settings_load(int new_phone)
{
    g_settings_noted = 0;
    if (new_phone)
        unlink(F_SETTINGS);
    mwr(ST(settings), access(F_SETTINGS, F_OK) ? N6230ISET_SEND : N6230ISET_NONE);
}

static int all_saved(void)
{
    for (int i = 0; i < FLASHES; i++)
        if (g_flash[i].saved != mrd(g_flash[i].gen_pa))
            return 0;
    return 1;
}

uint64_t g_gallery;  // when the phone finished unpacking its gallery; 0: it has not, or that is saved

void gallery_check(int stopped)         // F_NEW stays until the gallery is saved
{
    if (!g_gallery || (!stopped && mono_ms() - g_gallery < 5000u) || !all_saved())
        return;
    unlink(F_NEW);
    g_gallery = 0;
}

// Noted only once the phone's memory is on the card with the message in it
void settings_check(int stopped)
{
    static uint64_t since;

    if (g_settings_noted || mrd(ST(settings)) != N6230ISET_SENT) {
        since = 0;
        return;
    }
    if (!since)
        since = mono_ms();
    if (!stopped && mono_ms() - since < 5000u)
        return;
    if (!all_saved())
        return;
    saves_dir();
    put_file(F_SETTINGS, "sent\n");
    g_settings_noted = 1;
}

// ---- the start and the end of a run

// One flash into g_buf: FILE_READ, FILE_NONE, or -1. A damaged file gives way to the one before it, which a power cut
// during a save leaves behind
static int flash_read(const struct flash *s, int *damaged)
{
    int e;

    while ((e = read_whole(s->path, s->size)) != FILE_READ) {
        if (e == FILE_DAMAGED) {
            if (set_aside(s->path))
                return -1;
            *damaged = 1;
        } else if (e < 0 || replace_finish(s->path)) {
            return -1;
        } else if (access(s->path, F_OK)) {
            return errno == ENOENT ? FILE_NONE : -1;
        }
    }
    return replace_finish(s->path);
}

static int nand_load(const struct flash *s, int *damaged)       // into the phone's memory; as flash_read
{
    int have = nand_recover(s->path), bad;
    FILE *f;

    *damaged = have == NAND_OLDER || have == NAND_LOST;
    if (have < 0)
        return -1;
    if (have == NAND_NONE || have == NAND_LOST)
        return FILE_NONE;
    f = fopen(s->path, "rb");
    if (!f)
        return -1;
    bad = 0;
    for (uint32_t at = 0, n; at < s->size && !bad; at += n) {
        n = s->size - at < sizeof g_buf ? s->size - at : sizeof g_buf;
        bad = fread(g_buf, 1, n, f) != n;
        if (!bad)
            ddr_write(s->pa + at, g_buf, n);
    }
    fclose(f);
    return bad ? -1 : FILE_READ;
}

// Into the phone's memory: 0; -1 if the card can't be read. *new_phone: it has no flash of its own yet
int flash_load(int *new_phone)
{
    int damaged = 0, lost = 0;

    for (int i = 0; i < FLASHES; i++) {
        struct flash *s = &g_flash[i];
        int bad = 0, e = i == NAND ? nand_load(s, &bad) : flash_read(s, &bad);

        if (e < 0) {
            say("%s can't be read; nothing changed", s->path);
            osd("info 8000", "Can't read the saves.\nCheck the SD card.\nRestart phone to retry.");
            return -1;
        }
        damaged |= bad;
        lost |= bad && e == FILE_NONE;
        if (e == FILE_READ && i != NAND)
            ddr_write(s->pa, g_buf, s->size);
        else if (e != FILE_READ && i != NOR)    // erased: a new SIM is blank. The NOR's data comes with the firmware
            ddr_fill(s->pa, s->size, ~0u);
        *new_phone |= i == NOR && e;
        if (i == NAND && e && !access(F_CONTENT, F_OK)) {
            saves_dir();
            put_file(F_NEW, "");
        }
        s->saved = s->seen = 0;
        say("%s: %s", s->path, e ? "none yet" : "loaded");
    }
    ddr_fill(PL_NAND_DIRTY, PL_NAND_BLOCKS, 0);
    if (damaged)
        osd("info 10000", lost ? "Saves are damaged.\nSome data starts as new." :
                                 "Last save was damaged.\nStarting from the one\nbefore it.");
    return 0;
}

void flash_all_changed(void)            // the phone's last counts were never published: save whatever they say
{
    for (int i = 0; i < FLASHES; i++)
        g_flash[i].saved = ~mrd(g_flash[i].gen_pa);
}
