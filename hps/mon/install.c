// SPDX-License-Identifier: GPL-3.0-or-later
// "Install Java app", and the gallery of a new phone: the phone's own installer for content packs (0x1B53FC, which the
// service tool calls through the phone's file server) takes a pack that n6230ictl left in memory. Once the phone has
// started, a task that is about to open a file runs the installer first.
#include "mon.h"
#include "patch.h"

#define INSTALL_AT      (HZ * 3ull)             // a program: after the start's own files, before the wallpaper
#define INSTALL_MAX     (HZ * 20ull)            // it waits for memory without end when a program is too large
#define GALLERY_MAX     (HZ * 60ull)
#define OPEN            0x2DF0A8u               // open(name, flags, mode)
#define INSTALLER       0x1B53FCu
#define FIND            0x1B5434u               // in it: bl find(&after, &chunk, 'NAMF', last), the pack's next record
#define STORED          0x1B55C2u               // in it: a file is in its folder, new or in place of an older one
#define BACK            (PL_ROMMB_GPA + 0x100u) // where the installer returns to: an undefined instruction (guest_boot)
#define RECORDS         20u                     // the first record in a pack
#define UDF             0xDE30u

static const struct { uint32_t at; uint16_t op; } SITE[] = { { OPEN, 0xB5F8 }, { FIND, 0xF0EE }, { STORED, 0x1C20 } };
enum { NONE, WAITING, RUNNING };

static int g_state;
static uint32_t g_files, g_kept[6];
static int g_own_drive;                         // the phone has opened a file on C:
static uint64_t g_since;

static void site(unsigned i, int on)
{
    uint16_t *p = (uint16_t *)(g_nor + SITE[i].at), op = on ? UDF : SITE[i].op;

    *(uint16_t *)(g_nor + PROGRAM_SUM) += (uint16_t)(op - *p);  // the phone checks it at start
    *p = op;
    icache_sync();
}

static void finish(uint32_t result)
{
    ST->install = 0;
    ST->installed = result;
    mlog("install: result %u, %u files of programs stored", result, g_files);
}

int install_running(void) { return g_state == RUNNING; }

// once a millisecond
void install_tick(void)
{
    if (g_state == RUNNING && ST->install &&
        g_now - g_since > (ST->install == N6230IPACK_CONTENT ? GALLERY_MAX : INSTALL_MAX))
        finish(N6230INST_NO_ROOM);          // still running: n6230ictl restarts the phone
    if (g_state != NONE || !ST->install || (ST->install != N6230IPACK_CONTENT && g_now < INSTALL_AT))
        return;
    g_files = 0;
    g_own_drive = 0;
    guest_map_pack();
    g_state = WAITING;
    site(0, 1);
}

// A new phone's gallery: once the phone has made its own drive, C:, and before it looks there for its theme (at 2.2 s).
// Its first files there are the drive's own; the next one of the language pack's, on L:, is the time
static int too_early(uint32_t name)
{
    int own = *(const uint16_t *)name == 'C';

    g_own_drive |= own;
    return ST->install == N6230IPACK_CONTENT && (own || !g_own_drive);
}

static void open_goes_on(uint32_t *pc, uint32_t (*get)(unsigned), void (*set)(unsigned, uint32_t))
{
    uint32_t *sp = (uint32_t *)get(13) - 6;     // its first instruction: push {r3-r7, lr}

    for (unsigned i = 0; i < 5; i++)
        sp[i] = get(3u + i);
    sp[5] = get(14);
    set(13, (uint32_t)sp);
    *pc = OPEN + 2u;
}

// An undefined Thumb instruction at pc: 1 if it was one of these, and *pc is where the phone goes on
int install_trap(uint32_t *pc, uint32_t (*get)(unsigned), void (*set)(unsigned, uint32_t))
{
    static const uint8_t lost[6] = { 0, 1, 2, 3, 12, 14 };     // what a call may change

    if (g_state == WAITING && *pc == OPEN) {
        if (too_early(get(0))) {
            open_goes_on(pc, get, set);
            return 1;
        }
        site(0, 0);
        site(1, 1);
        site(2, 1);
        for (unsigned i = 0; i < 6; i++)
            g_kept[i] = get(lost[i]);
        set(14, BACK | 1u);
        g_state = RUNNING;
        g_since = g_now;
        *pc = INSTALLER;
        return 1;
    }
    if (g_state != RUNNING)
        return 0;
    if (*pc == FIND) {
        uint32_t last = get(5), *chunk = (uint32_t *)(get(13) + 0x5Cu);

        *chunk = PL_PACK_GPA;
        set(0, last ? last + *(uint32_t *)(last + 4u) : PL_PACK_GPA + RECORDS);
        *pc = FIND + 4u;
        return 1;
    }
    if (*pc == STORED) {
        g_files++;
        set(0, get(4));
        *pc = STORED + 2u;
        return 1;
    }
    if (*pc == BACK) {
        site(1, 0);
        site(2, 0);
        g_state = NONE;
        finish(g_files == 2u || ST->install == N6230IPACK_CONTENT ? N6230INST_DONE : N6230INST_NO_ROOM);
        for (unsigned i = 0; i < 6; i++)
            set(lost[i], g_kept[i]);
        *pc = OPEN;
        return 1;
    }
    return 0;
}
