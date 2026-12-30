// SPDX-License-Identifier: GPL-3.0-or-later
// The watcher: runs the phone while the core is loaded, follows the OSD, saves, and tells the user what went wrong.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>
#include "ctl.h"

volatile sig_atomic_t g_stop;
static void on_signal(int sig) { g_stop = sig; }

// ---- the core

#define NAME_WAIT_MS    100         // Main empties CORENAME before it writes the name: an empty one is read again

static int core_named(void)
{
    char name[32] = "";

    for (int i = 0; i < NAME_WAIT_MS && !name[0]; i++) {
        FILE *f = fopen("/tmp/CORENAME", "r");
        if (f) {
            if (!fgets(name, sizeof name, f))
                name[0] = 0;
            fclose(f);
        }
        if (!name[0])
            usleep(1000);
    }
    name[strcspn(name, "\r\n")] = 0;
    return !strcmp(name, CORE);
}

// The core writes a running count to DDR every millisecond: it is loaded and out of reset
static int core_alive(void)
{
    if (!core_named() || mrd(PL_CORE_MAGIC) != N6230I_CORE_MAGIC)
        return 0;
    uint32_t b = mrd(PL_CORE_BEAT);
    usleep(5000);
    return mrd(PL_CORE_BEAT) != b;
}

static uint32_t restarts(void) { return mrd(PL_CORE_OSD) & 0xFu; }
static uint32_t shutdowns(void) { return mrd(PL_CORE_OSD) >> 4 & 0xFu; }

enum { PHONE_OFF, PHONE_ON, PHONE_UNSAVED };    // UNSAVED: stopped, its changes only in DDR; never loaded over

static struct {
    int phone;                          // PHONE_*
    int want;                           // it is to start
    int quick;                          // how often it has reset within five minutes
    uint64_t started;                   // when it was started
    uint64_t left;                      // when Main was asked for its menu; 0: it was not
} g_w = { PHONE_OFF, 1, 0, 0, 0 };

#define NO_ROOM         "Too large or memory full."
#define UNSAVED_NOTE    "Can't save.\nPhone stopped, data kept.\nRestart phone to retry."

static int watch_stop(void)             // stops and saves: the new state
{
    // A phone that hangs with its interrupts off never answers, and core 1 stays in reset. Its flash is safe then too:
    // the monitor writes every change through to the DDR
    int ran = !cpu1_with_linux(), state;
    uint32_t why = ran && mrd(ST(state)) == N6230IST_PARKED ? mrd(ST(park_reason)) : N6230IPARK_NONE;

    card_halted();
    int e = phone_stop();
    mwr(PL_CORE_PUB, 0);                // a phone that hung may have left the gamepad shaking
    if (ran)
        clock_read();                   // only now: later its count stands still
    // A parked monitor has written everything out: its phone is saved even if Linux did not get core 1 back
    if (e && mrd(ST(state)) != N6230IST_PARKED) {
        if (strcmp(cpu1_state(), "held")) {
            say("no save: the monitor did not park and core 1 is not held");
            card_stop(0);
            return PHONE_UNSAVED;
        }
        flash_all_changed();
    }
    state = save_all() ? PHONE_UNSAVED : PHONE_OFF;
    if (ran && state == PHONE_OFF) {
        settings_check(1);
        gallery_check(1);
    }
    card_stop(why == N6230IPARK_OFF || why == N6230IPARK_RESET);
    return state;
}

// ---- "Install Java app" in the OSD: Main leaves the file's path in F_INSTALL

static void not_installed(const char *why)
{
    char b[128];

    snprintf(b, sizeof b, "Not installed:\n%s\n%s", g_java.title, why);
    osd("info 6000", b);
}

static int install_asked(int running)
{
    char path[1024], b[128];
    const char *why;

    if (running && mrd(ST(install)) && mrd(ST(phone_ms)) < 60000u)
        return 0;                       // the one before is not on the phone yet
    if (!access(F_NEW, F_OK))           // nor is a new phone's gallery: its turn comes when that is saved
        return 0;
    FILE *f = fopen(F_INSTALL, "r");
    if (!f)
        return 0;
    size_t n = fread(path, 1, sizeof path - 1, f);
    fclose(f);
    unlink(F_INSTALL);
    path[n] = 0;
    free(g_java.pack);
    why = java_pack(path, &g_java);
    if (!why && g_java.size > PL_PACK_SIZE) {
        free(g_java.pack);
        g_java.pack = NULL;
        why = NO_ROOM;
    }
    say("install: %s: %s", path, why ? why : g_java.name);
    if (why) {
        not_installed(why);
        return 0;
    }
    snprintf(b, sizeof b, "Installing\n%s\nThe phone restarts.", g_java.title);
    osd("note 9000", b);
    return 1;
}

static int install_result(void)         // 1: the phone must be restarted
{
    char b[128];
    uint32_t r = mrd(ST(installed));

    if (r == N6230INST_NONE) {          // a home screen without a wallpaper opens no file
        static uint32_t before;
        uint32_t ms = mrd(ST(phone_ms));

        if (mrd(ST(install)) == N6230IPACK_PROGRAM && before < 20000u && ms >= 20000u)
            osd("info 8000", "To finish installing, open\nApplications on the phone.");
        before = ms;
        return 0;
    }
    mwr(ST(installed), N6230INST_NONE);
    if (!access(F_NEW, F_OK) && !g_gallery) {
        say("the gallery's content: result %u", r);
        if (r == N6230INST_DONE) {
            g_gallery = mono_ms();
            return 0;
        }
        unlink(F_NEW);                  // it would fail the next time too
        osd("info 8000", "The gallery's content\ncould not be unpacked.");
        return r == N6230INST_NO_ROOM;
    }
    say("install: %s: result %u", g_java.name, r);
    if (r == N6230INST_DONE) {
        snprintf(b, sizeof b, "Installed:\n%s", g_java.title);
        osd("note 6000", b);
    } else {
        not_installed(NO_ROOM);
    }
    return r == N6230INST_NO_ROOM;      // its installer may still be waiting for memory
}

// ---- the phone's signal bars show the MiSTer's link: Ethernet all seven, Wi-Fi six, none the last one, with which the
// phone stays on its network. Wi-Fi drivers do not report a usable strength

static int link_file(const char *port, const char *entry)       // its number; -1: none
{
    char path[320];
    int n = -1;

    snprintf(path, sizeof path, "/sys/class/net/%s/%s", port, entry);
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    if (fscanf(f, "%d", &n) != 1)
        n = -1;
    fclose(f);
    return n;
}

static int link_has(const char *port, const char *entry)
{
    char path[320];

    snprintf(path, sizeof path, "/sys/class/net/%s/%s", port, entry);
    return !access(path, F_OK);
}

static void signal_check(void)
{
    static uint64_t next;
    static uint32_t before;
    uint32_t level = 105;                       // -dBm
    struct dirent *e;

    if (mono_ms() < next)
        return;
    next = mono_ms() + 4000u;
    DIR *d = opendir("/sys/class/net");
    if (!d)
        return;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || link_file(e->d_name, "carrier") != 1)
            continue;
        if (link_has(e->d_name, "phy80211") || link_has(e->d_name, "wireless"))
            level = level < 85u ? level : 85u;
        else if (link_has(e->d_name, "device") && link_file(e->d_name, "type") == 1)
            level = 62;
    }
    closedir(d);
    if (level != before)
        say("signal: -%u dBm", level);
    before = level;
    mwr(ST(signal), level);
}

// The phone's own switch-off, by its power key, so it closes its files itself. Returns once the monitor has parked, or
// after OFF_WAIT_MS: then the caller stops it as it is
#define OFF_HOLD_MS     3000u
#define OFF_WAIT_MS     30000u
static void phone_switch_off(void)
{
    uint64_t from = mono_ms(), ms = 0;

    mwr(ST(keys), 1u << N6230IK_POWER);
    while (ms < OFF_WAIT_MS && !g_stop && core_alive() && mrd(ST(state)) == N6230IST_RUN) {
        usleep(50000);
        ms = mono_ms() - from;
        if (ms >= OFF_HOLD_MS)
            mwr(ST(keys), 0);
    }
    if (ms >= OFF_WAIT_MS)
        say("watch: the phone did not switch itself off in %u s", OFF_WAIT_MS / 1000u);
    else if (mrd(ST(state)) == N6230IST_PARKED)
        say("watch: the phone %s",
            mrd(ST(park_reason)) == N6230IPARK_OFF ? "switched itself off" : "stopped by itself");
}

// The phone is off and everything is saved: has Main load its menu. Its n6230i_leave ends this controller
static void exit_to_menu(void)
{
    static const char load[] = "load_core menu.rbf\n";
    int fd;

    sync();
    say("watch: all saved: to the MiSTer menu");
    fd = open("/dev/MiSTer_cmd", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0 || write(fd, load, sizeof load - 1) != (ssize_t)sizeof load - 1)
        say("/dev/MiSTer_cmd: %s", strerror(errno));
    if (fd >= 0)
        close(fd);
}

// The phone stopped by itself: saves, and says why
static void phone_parked(void)
{
    uint32_t why = mrd(ST(park_reason));
    // not when it reset at once: then the next start has it
    int cut = mrd(ST(install)) == N6230IPACK_PROGRAM && !g_java.pack;

    say("watch: the phone stopped itself, reason %u", why);
    if (why == N6230IPARK_FATAL || why == N6230IPARK_RESET) {
        FILE *f = fopen(F_FAULT, "w");
        if (f) {
            log_print(f, ~0u, 0);
            fclose(f);
        }
    }
    g_w.phone = watch_stop();
    if (why == N6230IPARK_RESET && g_w.phone == PHONE_OFF) {
        g_w.quick = mono_ms() - g_w.started < 300000u ? g_w.quick + 1 : 0;
        g_w.want = g_w.quick < 3;
        if (!g_w.want)
            say("watch: the phone reset itself %d times, each soon after its start: left off", g_w.quick);
    } else if (why == N6230IPARK_FATAL) {
        osd("info 8000", "Phone crashed.\nRestart phone to retry.\nLog: games/6230i/fault.log");
    } else if (why == N6230IPARK_OFF) {
        osd("info 4000", "Phone is off.\nRestart phone to start it.");
    }
    if (cut && g_w.want) {
        say("install: %s: the phone stopped before the end", g_java.name);
        not_installed("Phone stopped. Try again.");
    }
    if (g_w.phone == PHONE_UNSAVED)
        osd("info 8000", UNSAVED_NOTE);
}

static void phone_wanted(void)          // starts it; first saves what an earlier stop could not
{
    g_w.want = 0;
    g_w.left = 0;
    if (g_w.phone == PHONE_UNSAVED)
        g_w.phone = watch_stop();
    if (g_w.phone == PHONE_UNSAVED) {
        osd("info 8000", UNSAVED_NOTE);
        return;
    }
    g_w.started = mono_ms();
    g_w.phone = phone_start() ? PHONE_OFF : PHONE_ON;
    if (g_w.phone == PHONE_OFF) {
        phone_stop();
        card_stop(0);
    }
}

static void phone_restart(void)         // asked for by the user
{
    if (g_w.phone == PHONE_ON)
        g_w.phone = watch_stop();
    g_w.quick = 0;
    g_w.want = 1;
}

static void shutdown_and_exit(void)
{
    say("watch: OSD: shutdown and exit");
    osd("info 60000", "Shutting down...");
    if (g_w.phone == PHONE_ON && mrd(PL_CORE_PUB) & PL_PUB_VALID)       // else it has no screen yet
        phone_switch_off();
    if (g_w.phone != PHONE_OFF)
        g_w.phone = watch_stop();
    g_w.want = 0;
    if (g_w.phone == PHONE_UNSAVED) {
        osd("info 8000", UNSAVED_NOTE);
    } else if (!g_stop) {
        exit_to_menu();
        g_w.left = mono_ms();
    }
}

enum { CORE_HERE, CORE_SILENT, CORE_GONE };
static int core_state(void)
{
    static uint64_t lost;               // since when it is silent

    if (!core_named()) {
        say("watch: another core is loaded");
        return CORE_GONE;
    }
    if (core_alive()) {
        lost = 0;
        return CORE_HERE;
    }
    if (!lost)
        lost = mono_ms();
    if (mono_ms() - lost < 3000u)
        return CORE_SILENT;
    say("watch: the core has been silent for 3 s");
    return CORE_GONE;
}

static int watch_lock(void)             // 0: this is the only controller
{
    int tries = 0;

    g_lock = open(F_LOCKFILE, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    while (g_lock < 0 || flock(g_lock, LOCK_EX | LOCK_NB)) {
        if (g_lock < 0 || ++tries > 30)
            return -1;
        usleep(100000);
    }
    return 0;
}

static const char *watch_end(int gone)  // the last save; how it went, for Main
{
    if (g_w.phone == PHONE_OFF) {
        phone_stop();
        return "none\n";
    }
    if (gone) {                         // the DDR is another core's now
        phone_stop();
        card_stop(0);
        return "lost\n";
    }
    return watch_stop() == PHONE_OFF ? "saved\n" : "failed\n";
}

int cmd_watch(void)
{
    struct sigaction sa;
    char pid[16];

    setvbuf(stdout, NULL, _IOLBF, 0);           // the log, shared with the card worker and n6230idec
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    if (watch_lock()) {
        say("another controller is running");
        return 0;
    }
    snprintf(pid, sizeof pid, "%d\n", (int)getpid());
    unlink(F_FINAL);
    put_file(F_PID, pid);
    say("watch: started, pid %d", (int)getpid());

    // Main starts this before it writes CORENAME, and the core comes out of reset later still
    for (int i = 0; i < 100 && !g_stop && !core_alive(); i++)
        usleep(100000);

    uint32_t osd_seen = restarts(), off_seen = shutdowns();
    int core = CORE_HERE;
    for (; !g_stop; usleep(100000)) {
        core = core_state();
        if (core == CORE_GONE)
            break;
        if (core == CORE_SILENT)
            continue;
        if (shutdowns() != off_seen) {
            off_seen = shutdowns();
            shutdown_and_exit();
            continue;
        }
        if (g_w.left && mono_ms() - g_w.left >= 10000u) {       // Main didn't load it
            osd("info 8000", "Phone is off.\nRestart phone to start it.");
            g_w.left = 0;
        }
        if (g_w.phone == PHONE_ON && mrd(ST(state)) == N6230IST_PARKED)
            phone_parked();
        if (restarts() != osd_seen) {
            osd_seen = restarts();
            say("watch: OSD: restart the phone");
            phone_restart();
        }
        if (install_asked(g_w.phone == PHONE_ON))
            phone_restart();
        if (g_w.want && !g_stop)
            phone_wanted();
        if (g_w.phone == PHONE_ON && mrd(ST(state)) == N6230IST_RUN) {
            helpers_check();
            signal_check();
            autosave();
            settings_check(0);
            gallery_check(0);
        }
        if (g_w.phone == PHONE_ON && install_result()) {
            g_w.phone = watch_stop();
            g_w.want = 1;
        }
    }
    if (g_stop)
        say("watch: signal %d", (int)g_stop);
    const char *final = watch_end(core == CORE_GONE);
    put_file(F_FINAL, final);
    say("watch: stopped, last save: %.*s", (int)strcspn(final, "\n"), final);
    unlink(F_PID);
    flock(g_lock, LOCK_UN);
    close(g_lock);
    return 0;
}
