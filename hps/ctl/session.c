// SPDX-License-Identifier: GPL-3.0-or-later
// Starting and stopping the phone: core 1, the monitor, the helper programs and the memory card's worker.
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include "card.h"
#include "ctl.h"
#include "firmware.h"
#include "../common/n6230i_net.h"

int cpu1_with_linux(void) { return !strcmp(cpu1_state(), "linux"); }

// ---- the helpers

// n6230idec decodes the phone's music and clips, n6230inet joins its packet data to the Internet. Both write to the
// phone's DDR, so they must be gone before another core has that
static struct helper { const char *path; pid_t pid; uint64_t since; }
    g_helpers[] = { { F_DEC, 0, 0 }, { F_NET, 0, 0 } };
#define HELPERS     (sizeof g_helpers / sizeof g_helpers[0])

static void helper_start(struct helper *h)
{
    h->since = mono_ms();
    h->pid = fork();
    if (!h->pid) {
        execl(h->path, h->path, (char *)NULL);
        say("%s: %s", h->path, strerror(errno));
        _exit(1);
    }
}

static void helpers_start(void)
{
    for (unsigned i = 0; i < HELPERS; i++)
        helper_start(&g_helpers[i]);
}

static void helpers_stop(void)
{
    for (unsigned i = 0; i < HELPERS; i++) {
        if (g_helpers[i].pid > 0) {
            kill(g_helpers[i].pid, SIGKILL);
            waitpid(g_helpers[i].pid, NULL, 0);
        }
        g_helpers[i].pid = 0;
    }
}

void helpers_check(void)                // started again if it died, unless it does so at once
{
    for (unsigned i = 0; i < HELPERS; i++) {
        struct helper *h = &g_helpers[i];
        int status;

        if (h->pid <= 0 || waitpid(h->pid, &status, WNOHANG) != h->pid)
            continue;
        h->pid = 0;
        say("%s ended, status %x", h->path, (unsigned)status);
        if (mono_ms() - h->since > 5000u)
            helper_start(h);
    }
}

// The memory card's worker (card.c)
static pid_t g_card;
int g_lock = -1;                        // F_LOCKFILE, held while this controller runs
static volatile sig_atomic_t g_card_clean, g_card_halted;       // in the worker: see card_worker
static void on_clean(int sig) { (void)sig; g_card_clean = 1; }
static void on_halted(int sig) { (void)sig; g_card_halted = 1; }

static void card_start(void)
{
    volatile struct n6230icard_io *io = (volatile struct n6230icard_io *)(g_win + (PL_CARD_IO - MON_WIN_PA));

    for (uint32_t i = 0; i < sizeof *io / 4u; i++)
        mwr(PL_CARD_IO + 4u * i, 0);
    g_card = fork();
    if (!g_card) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        close(g_lock);                          // else a killed controller's lock stays until this is done
        signal(SIGUSR1, on_clean);
        signal(SIGUSR2, on_halted);
        dup2(STDOUT_FILENO, STDERR_FILENO);
        setpriority(PRIO_PROCESS, 0, -10);      // the phone waits for it
        g_stop = 0;
        card_worker(F_CARD, io, g_win + (PL_CARD_BUF - MON_WIN_PA), &g_stop, &g_card_halted, &g_card_clean,
                    osd);
        fflush(NULL);
        _exit(0);
    }
    // it may have the last run's changes to write back first
    while (g_card > 0 && !io->ready && waitpid(g_card, NULL, WNOHANG) != g_card)
        usleep(5000);
    if (!io->ready)
        g_card = 0;
}

void card_halted(void)                  // the phone is about to be stopped
{
    if (g_card > 0)
        kill(g_card, SIGUSR2);
}

// Once the phone has stopped; back when its changes are in the folder. clean: it had switched off or reset. Its journal
// is safe whatever happens, so the flash is saved first
void card_stop(int clean)
{
    if (g_card > 0) {
        if (clean)
            kill(g_card, SIGUSR1);
        kill(g_card, SIGTERM);
        while (waitpid(g_card, NULL, 0) < 0 && errno == EINTR)
            ;
    }
    g_card = 0;
}

struct java g_java;                     // to be installed at the next start: g_java.pack

static int pack_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    size_t n;

    if (!f)
        return -1;
    n = fread(g_buf, 1, PL_PACK_SIZE, f);
    fclose(f);
    if (!n)
        return -1;
    ddr_write(PL_PACK_BASE, g_buf, (uint32_t)(n + 3) & ~3u);
    return 0;
}

static int unreadable(const char *path)
{
    say("%s: unreadable, or not whole", path);
    osd("info 8000", "Firmware unreadable.\nDelete nor.bin and\nstart again.");
    return -1;
}

static int firmware_load(void)          // makes nor.bin first where there is none
{
    enter_folder();
    if (access(F_NOR, F_OK)) {
        osd("info 20000", "Preparing firmware...");
        const char *why = firmware_make(FW_DIR);
        osd(why ? "info 10000" : "info 1000", why ? why : "Preparing firmware...");
        if (why)
            return -1;
    }
    if (read_whole(F_NOR, PL_NOR_SIZE))
        return unreadable(F_NOR);
    ddr_write(PL_NOR_BASE, g_buf, PL_NOR_SIZE);
    return 0;
}

// The language pack goes over what was saved, so another one can be chosen without losing the phone's own files
static int language_load(void)
{
    if (read_whole(F_PACK, PACK_SIZE))
        return unreadable(F_PACK);
    ddr_write(PL_NAND_BASE + PL_NAND_PACK * PL_NAND_BLOCK, g_buf, PL_NAND_PACK_BLOCKS * PL_NAND_BLOCK);
    ddr_write(PL_NAND_BASE + PL_NAND_LAYOUT * PL_NAND_BLOCK, g_buf + PL_NAND_PACK_BLOCKS * PL_NAND_BLOCK,
              PL_NAND_BLOCK);
    return 0;
}

static uint32_t pack_stage(void)        // what the phone is to install: N6230IPACK_*
{
    g_gallery = 0;
    if (!access(F_NEW, F_OK) && !pack_load(F_CONTENT)) {
        say("the phone unpacks its gallery");
        return N6230IPACK_CONTENT;
    }
    unlink(F_NEW);
    if (!g_java.pack)
        return N6230IPACK_NONE;
    ddr_write(PL_PACK_BASE, g_java.pack, g_java.size);
    return N6230IPACK_PROGRAM;
}

#define NOT_STARTED "Phone didn't start.\nRestart phone to retry.\nLog: " F_LOG

static int phone_wait(uint32_t pack)    // 0: it runs, or it ran and reset itself at once: the caller starts it again
{
    for (int t = 0; t < 300; t++) {
        usleep(10000);
        if (mrd(ST(magic)) != N6230IST_MAGIC)
            continue;
        if (mrd(ST(state)) == N6230IST_PARKED) {
            if (mrd(ST(park_reason)) == N6230IPARK_RESET)
                return 0;
            break;
        }
        if (mrd(ST(guest)) == 1u && mrd(ST(heartbeat)) > 1u) {
            if (pack == N6230IPACK_PROGRAM) {
                free(g_java.pack);      // once only: a phone that fails on it later starts without it
                g_java.pack = NULL;
            }
            helpers_start();
            say("the phone runs");
            return 0;
        }
    }
    say("the phone did not start: magic %08x, state %u, fault %u", mrd(ST(magic)), mrd(ST(state)), mrd(ST(fault)));
    osd("info 8000", NOT_STARTED);
    return -1;
}

int phone_start(void)
{
    static uint32_t img[PL_MON_SIZE / 4];
    int new_phone = 0;
    size_t n;

    if (mem_open())
        return -1;
    // offline but not held in reset: an earlier monitor may still run there, and its image is about to be rewritten
    if (!strcmp(cpu1_state(), "offline"))
        say("an earlier monitor stopped first: %s", cpu1_error(cpu1_recover()));
    mwr(PL_CORE_PUB, 0);                // at once: whatever stands there would shake the gamepad
    FILE *f = fopen(F_MON, "rb");
    if (!f) {
        say("%s: %s", F_MON, strerror(errno));
        osd("info 8000", "Core files missing.\nInstall the core again.");
        return -1;
    }
    memset(img, 0, sizeof img);
    n = fread(img, 1, sizeof img, f);
    fclose(f);
    if (!n || firmware_load() || flash_load(&new_phone) || language_load())
        return -1;
    card_start();
    for (uint32_t i = 0; i < sizeof(struct n6230inet) / 4u; i++)
        mwr(PL_NET_BASE + 4u * i, 0);
    ddr_write(PL_MON_BASE, img, (uint32_t)(n + 3) & ~3u);
    mwr(ST(magic), 0);
    mwr(ST(keys), 0);
    mwr(ST(speed), 0);
    mwr(ST(nor_gen), 0);
    mwr(ST(nand_gen), 0);
    mwr(ST(sim_gen), 0);
    mwr(ST(installed), N6230INST_NONE);
    uint32_t pack = pack_stage();
    mwr(ST(install), pack);
    clock_load();
    settings_load(new_phone);
    mwr(ST(park_req), N6230IPARK_NONE);  // before BOOT: a request from Main after that is kept
    mwr(ST(state), N6230IST_BOOT);
    __sync_synchronize();
    int e = cpu1_take(PL_MON_BASE);
    if (e) {
        say("core 1 not taken: %s", cpu1_error(e));
        osd("info 8000", NOT_STARTED);
        return -1;
    }
    return phone_wait(pack);
}

// park the monitor and give core 1 back; nonzero if it did not come back
int phone_stop(void)
{
    helpers_stop();
    if (cpu1_with_linux())
        return 0;
    int e = cpu1_recover();
    say("phone stopped: %s, core 1 %s", cpu1_error(e), cpu1_state());
    return e || !cpu1_with_linux();
}
