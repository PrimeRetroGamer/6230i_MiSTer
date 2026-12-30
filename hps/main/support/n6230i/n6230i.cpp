// SPDX-License-Identifier: GPL-3.0-or-later
// 6230i core support for Main_MiSTer (MiSTer_6230i).
// - n6230i_init: when the core loads, start `n6230ictl watch`, the phone's controller. Its lock makes a second start
//   (after a Main restart) exit, and it stops by itself once another core loads.
// - n6230i_poll (Main's core_poll): show the controller's messages. It renames F_INFO into place, one of
//     "info <ms>\n<text>"  a message box
//     "note <ms>\n<text>"  a small note in the screen corner (Main's Info)
//   and each new file is shown once for <ms> milliseconds, when no menu is open.
// - n6230i_leave (Main's fpga_load_rbf, once the core's file is open, and reboot): stop the controller, which parks the
//   monitor and gives core 1 back to Linux. The next core's Main pins itself to core 1 once, at its start.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../hardware.h"
#include "../../menu.h"
#include "../../user_io.h"
#include "n6230i.h"
#include "n6230i_files.h"
#include "n6230i_platform.h"
#include "n6230i_status.h"

#define N6230I_TITLE "6230i"

static int active;
static unsigned long next_poll;
static struct timespec shown;

// Move Main's threads from CPU 1 (which the phone will take) to CPU 0, so taking CPU 1 offline never has to push
// a busy thread off it.
static void leave_cpu1(void)
{
    cpu_set_t cpus;
    DIR *dir = opendir("/proc/self/task");
    struct dirent *e;

    CPU_ZERO(&cpus);
    CPU_SET(0, &cpus);
    if (!dir) {
        sched_setaffinity(0, sizeof cpus, &cpus);
        return;
    }
    while ((e = readdir(dir)))
        if (e->d_name[0] != '.')
            sched_setaffinity((pid_t)atoi(e->d_name), sizeof cpus, &cpus);
    closedir(dir);
    sched_yield();
}

// Start the controller detached (double fork) and report real failures. The first child's exit status says if the
// second fork worked; a close-on-exec pipe says if the exec did (a failed exec writes its errno there).
static void start_watch(void)
{
    int pfd[2];

    if (pipe2(pfd, O_CLOEXEC)) {
        printf("N6230i: controller not started: %s\n", strerror(errno));
        return;
    }
    pid_t pid = fork();

    if (pid < 0) {
        printf("N6230i: controller not started: fork: %s\n", strerror(errno));
        close(pfd[0]);
        close(pfd[1]);
        return;
    }
    if (pid > 0) {
        int st = 0, e = 0;
        ssize_t r;

        close(pfd[1]);
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
            ;
        while ((r = read(pfd[0], &e, sizeof e)) < 0 && errno == EINTR)
            ;
        close(pfd[0]);
        if (!WIFEXITED(st) || WEXITSTATUS(st))
            printf("N6230i: controller not started: fork: %s\n", strerror(WIFEXITED(st) ? WEXITSTATUS(st) : EINTR));
        else if (r > 0)
            printf("N6230i: controller not started: %s: %s\n", F_CTL, strerror(e));
        return;
    }
    // first child: detach, then leave the grandchild to init
    close(pfd[0]);
    setsid();
    pid_t g = fork();

    if (g < 0)
        _exit(errno ? errno : 1);
    if (g)
        _exit(0);

    // Main pins itself to CPU 1 and may run with a raised priority; the controller must not inherit either
    cpu_set_t cpus;
    struct sched_param sp = {};
    sigset_t none;

    CPU_ZERO(&cpus);
    for (int i = 0; i < CPU_SETSIZE; i++)
        CPU_SET(i, &cpus);
    sched_setaffinity(0, sizeof cpus, &cpus);
    sched_setscheduler(0, SCHED_OTHER, &sp);
    setpriority(PRIO_PROCESS, 0, 0);
    for (int s = 1; s < NSIG; s++)
        signal(s, SIG_DFL);
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);

    int in = open("/dev/null", O_RDONLY), out = open(F_LOG, O_WRONLY | O_CREAT | O_APPEND, 0644);

    if (in >= 0)
        dup2(in, 0);
    if (out >= 0) {
        dup2(out, 1);
        dup2(out, 2);
    }
    for (int fd = 3; fd < 1024; fd++)
        if (fd != pfd[1])
            close(fd);
    execl(F_CTL, F_CTL, "watch", (char *)NULL);
    int e = errno;

    _exit(write(pfd[1], &e, sizeof e) == sizeof e ? 127 : 126);
}

void n6230i_init(const char *core_name)
{
    struct stat sb;

    active = !strcasecmp(core_name, "6230i");
    if (!active)
        return;
    core_poll = n6230i_poll;   // Main calls it from user_io_poll
    // a message written before this Main started is not shown again
    if (!stat(F_INFO, &sb))
        shown = sb.st_mtim;
    if (access(F_CTL, X_OK)) {
        printf("N6230i: %s is missing\n", F_CTL);
        return;
    }
    leave_cpu1();
    start_watch();
}

// In a message box: a space before each line, off the title's stripe, and the lines in the middle of its eight rows
static void show_message(const char *text, int ms)
{
    char buf[256];
    size_t n = 0;
    int lines = 1;

    for (const char *c = text; *c; c++)
        lines += *c == '\n';
    for (int row = 1; row < (8 - lines) / 2; row++)     // Main's text starts on the second row
        buf[n++] = '\n';
    buf[n++] = ' ';
    for (; *text && n < sizeof buf - 2; text++) {
        buf[n++] = *text;
        if (*text == '\n')
            buf[n++] = ' ';
    }
    buf[n] = 0;
    InfoMessage(buf, ms, N6230I_TITLE);
}

void n6230i_poll(void)
{
    struct stat sb;
    char buf[512];
    int ms;

    if (!active || (next_poll && !CheckTimer(next_poll)))
        return;
    next_poll = GetTimer(200);
    if (user_io_osd_is_visible())       // InfoMessage would drop it: it comes when the menu closes
        return;
    if (stat(F_INFO, &sb) || (sb.st_mtim.tv_sec == shown.tv_sec && sb.st_mtim.tv_nsec == shown.tv_nsec))
        return;
    shown = sb.st_mtim;

    int fd = open(F_INFO, O_RDONLY);

    if (fd < 0)
        return;

    ssize_t n = read(fd, buf, sizeof buf - 1);

    close(fd);
    if (n <= 0)
        return;
    buf[n] = 0;

    char *text = strchr(buf, '\n');

    if (!text)
        return;
    *text++ = 0;
    if (sscanf(buf, "info %d", &ms) == 1)
        show_message(text, ms);
    else if (sscanf(buf, "note %d", &ms) == 1)
        Info(text, ms);
}

int n6230i_install(const char *path)
{
    const char *ext = strrchr(path, '.');

    // Main also passes its own files this way, such as the core's as it loads
    if (!active || !ext || (strcasecmp(ext, ".jar") && strcasecmp(ext, ".jad")))
        return 0;
    FILE *f = fopen(F_INSTALL ".new", "w");

    if (!f)
        return 1;
    int ok = fputs(getFullPath(path), f) >= 0;
    if (!fclose(f) && ok)
        rename(F_INSTALL ".new", F_INSTALL);      // n6230ictl tells the user how it goes
    return 1;
}

// the controller's pid if it is running: n6230ictl writes F_PID once it holds the lock
static pid_t watch_pid(void)
{
    char buf[64];
    FILE *f = fopen(F_PID, "r");
    long pid = 0;

    if (!f)
        return 0;
    if (fscanf(f, "%ld", &pid) != 1)
        pid = 0;
    fclose(f);
    if (pid <= 1)
        return 0;
    snprintf(buf, sizeof buf, "/proc/%ld/comm", pid);
    f = fopen(buf, "r");
    if (!f)
        return 0;
    int ours = fgets(buf, sizeof buf, f) && !strncmp(buf, "n6230ictl", 8);
    fclose(f);
    return ours ? (pid_t)pid : 0;
}

// Used when the controller is gone but the monitor may still run on core 1, and so in the DDR the next core will use.
// Ask it to park through the status page: parked, it sits with interrupts off until a controller recovers core 1.
static const char *park_monitor(void)
{
    int fd = open("/dev/mem", O_RDWR | O_SYNC);

    if (fd < 0)
        return "no /dev/mem";
    void *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, PL_STATUS_BASE);
    close(fd);
    if (m == MAP_FAILED)
        return "status page not mapped";

    volatile struct n6230ist *st = (volatile struct n6230ist *)m;
    const char *r = st->magic == N6230IST_MAGIC && st->state == N6230IST_PARKED ? "parked" : "not running";

    // RUN, or BOOT (a start under way: n6230ictl writes BOOT, then the monitor its magic and RUN). A request made
    // during BOOT is kept and the monitor parks before the phone starts.
    if ((st->magic == N6230IST_MAGIC || st->state == N6230IST_BOOT) &&
        (st->state == N6230IST_RUN || st->state == N6230IST_BOOT)) {
        st->park_req = N6230IPARK_REQUEST;
        __sync_synchronize();
        for (int i = 0; i < 200 && st->state != N6230IST_PARKED; i++)   // 10 s: a start's flash load
            usleep(50000);
        r = st->state == N6230IST_PARKED ? "parked" : "did not park";
    }
    munmap(m, 4096);
    return r;
}

// Core 1's owner: 1 if it can't be the monitor's (online in Linux or held in reset),
// 0 if it may be, -1 if neither could be read
static int cpu1_not_monitor(void)
{
    char c = 0;
    int r = -1, fd = open("/sys/devices/system/cpu/cpu1/online", O_RDONLY);

    if (fd >= 0) {
        if (read(fd, &c, 1) == 1)
            r = c == '1';
        close(fd);
        if (r == 1)
            return 1;
    }
    fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (fd < 0)
        return r;
    void *m = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, PL_RSTMGR_MPUMODRST & ~0xFFFu);
    close(fd);
    if (m == MAP_FAILED)
        return r;
    int held = (*(volatile uint32_t *)((char *)m + (PL_RSTMGR_MPUMODRST & 0xFFFu)) & PL_MPUMODRST_CPU1) != 0;
    munmap(m, 4096);
    return held ? 1 : 0;
}

static int pid_alive(pid_t pid)
{
    return !kill(pid, 0) || errno != ESRCH;
}

// Before another core loads: 1 once nothing of the 6230i's runs any more, else 0.
// Ask the controller to stop: it saves the flash, parks the monitor, returns core 1 to Linux and frees its lock.
// If it doesn't stop in time it is killed; a save replaces its file only when complete, so only the last changes are
// lost. Then core 1 must be quiet: online in Linux, held in reset, or the monitor parked on request.
int n6230i_leave(void)
{
    if (!active)
        return 1;
    pid_t pid = watch_pid();
    unsigned long t0 = GetTimer(0);

    if (pid) {
        kill(pid, SIGTERM);
        // The lock frees once the controller has parked the monitor and exited. An unacked park holds core 1 in
        // reset (cpu1.c, after about 2 s); Linux bringing it online takes up to 2 s more, and a big save longer:
        // it gets 60 s. Without a usable lock file, wait for the process to exit.
        int fd = open(F_LOCKFILE, O_RDWR), freed = 0;
        for (int i = 0; i < 1200; i++) {
            if (fd >= 0 ? !flock(fd, LOCK_EX | LOCK_NB) : !pid_alive(pid)) {
                freed = 1;
                break;
            }
            usleep(50000);
        }
        if (fd >= 0) {
            if (freed)
                flock(fd, LOCK_UN);
            close(fd);
        }
        printf("N6230i: controller %s after %lu ms\n", freed ? "stopped" : "still running", GetTimer(0) - t0);
        // Report the final save: the next core takes the DDR and any unsaved changes with it.
        // Only a warning, since nothing is left to save them with.
        char res[16] = "";
        FILE *f = fopen(F_FINAL, "r");
        if (f) {
            if (!fgets(res, sizeof res, f))
                res[0] = 0;
            fclose(f);
        }
        printf("N6230i: final save: %s", res[0] ? res : "no result\n");
        if (!strncmp(res, "failed", 6) || !strncmp(res, "lost", 4) || !res[0]) {
            show_message("Last changes not saved.\nLog: " F_LOG, 5000);
            usleep(1500000);
        }
        if (pid_alive(pid)) {
            kill(pid, SIGKILL);
            for (int i = 0; i < 40 && pid_alive(pid); i++)
                usleep(50000);
            printf("N6230i: controller %s\n", pid_alive(pid) ? "did not die" : "killed");
            if (pid_alive(pid))
                return 0;                   // still there: it may yet start the phone
        }
    }
    int where = cpu1_not_monitor();
    if (where == 1) {
        active = 0;
        printf("N6230i: core 1 is Linux's or held in reset\n");
        return 1;
    }
    const char *r = park_monitor();
    printf("N6230i: core 1 %s; monitor %s\n", where ? "unknown" : "not Linux's", r);
    if (!strcmp(r, "parked")) {
        active = 0;
        return 1;
    }
    return 0;
}

void n6230i_refused(void)
{
    printf("N6230i: core switch refused: core 1 not shown quiet\n");
    show_message("Phone didn't stop.\nCore not changed.\nRetry or reboot.", 6000);
}
