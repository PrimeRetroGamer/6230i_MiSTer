// SPDX-License-Identifier: GPL-3.0-or-later
// The memory card's worker. A 6230i has its card under the battery, so the card never changes
// while the phone runs: the folder is read when the phone starts and written back when it stops.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>
#include "card.h"
#include "card_store.h"
#include "ctl.h"

#define IDLE_MS   100u      // idle this long: poll less often
#define MARK_MS   1000u     // quiet this long after a write: the phone's updates are complete
#define SETTLE_MS 3000u     // tell of a change to the folder this long after the last one

#define PROBLEM     "info 6000"      // the kind of notice, as osd() takes it
#define NOT_WRITTEN "Memory card not saved.\nRetries at the next start."
#define NO_ROOM     "Memory card not saved.\nThe drive is full.\nFree space outside memcard."
#define LEFT_OUT    "Some card files not saved.\nTheir names can't be used.\nLog: " F_LOG

static const char *not_written(int error) { return error == ENOSPC ? NO_ROOM : NOT_WRITTEN; }

// Whole sectors to or from the shared buffer. /dev/mem maps that strongly ordered, where each store waits for the last:
// 32 bytes an instruction instead of 4. That side must be aligned to 8 bytes
static void burst_copy(volatile void *to, const volatile void *from, uint32_t bytes)
{
    for (uint32_t n = bytes / 64u; n; n--)
        __asm__ volatile(".fpu neon\n\t"
                         "vld1.64 {d0-d3}, [%0]!\n\t"
                         "vld1.64 {d4-d7}, [%0]!\n\t"
                         "vst1.64 {d0-d3}, [%1]!\n\t"
                         "vst1.64 {d4-d7}, [%1]!"
                         : "+r"(from), "+r"(to)
                         :
                         : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "memory");
}

// ---- changes to the folder from outside: the phone has them after a restart

static void watch_tree(int fd, const char *path, unsigned depth)
{
    DIR *d;

    if (inotify_add_watch(fd, path,
                          IN_CREATE | IN_DELETE | IN_CLOSE_WRITE | IN_MOVED_FROM | IN_MOVED_TO | IN_ONLYDIR) < 0 ||
        depth >= 16u || !(d = opendir(path)))
        return;
    for (struct dirent *e; (e = readdir(d));) {
        char sub[512];
        struct stat st;

        if (e->d_name[0] == '.' || (size_t)snprintf(sub, sizeof sub, "%s/%s", path, e->d_name) >= sizeof sub ||
            lstat(sub, &st) || !S_ISDIR(st.st_mode))
            continue;
        watch_tree(fd, sub, depth + 1u);
    }
    closedir(d);
}

static bool watch_changed(int fd)
{
    char buffer[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    bool changed = false;
    ssize_t n;

    while (fd >= 0 && (n = read(fd, buffer, sizeof buffer)) > 0)
        for (char *p = buffer; p < buffer + n;) {
            const struct inotify_event *e = (const void *)p;

            changed |= (e->mask & IN_Q_OVERFLOW) || (e->len && e->name[0] != '.');
            p += sizeof *e + e->len;
        }
    return changed;
}

// ---- the worker

static struct card_store *folder_open(const char *dir, void (*notice)(const char *kind, const char *text))
{
    struct card_store *c = card_open(dir);

    // a controller that was killed may have left its worker, still writing back
    for (int i = 0; !c && errno == EWOULDBLOCK && i < 600; i++) {
        usleep(100000);
        c = card_open(dir);
    }
    if (!c && errno == ENOENT && !mkdir(dir, 0755))
        c = card_open(dir);
    if (!c) {
        int error = errno;

        printf("card: %s: %s; no card\n", dir, strerror(error));
        notice(PROBLEM, error == ENOSPC ? NO_ROOM :
                        error == ENFILE ? "Too many files in memcard.\nPut some into folders." :
                        error == EFBIG ? "Memory card folder too big.\n1 GB at most." :
                                         "Can't open memory card.\nLog: " F_LOG);
    } else if (card_unsaved(c)) {
        notice(PROBLEM, not_written(card_unsaved(c)));
    } else if (card_left_out(c)) {
        notice(PROBLEM, LEFT_OUT);
    }
    return c;
}

static int request(struct card_store *c, volatile struct n6230icard_io *io, volatile void *buffer)    // 0 or an errno
{
    static uint64_t batch[N6230ICARD_BATCH * N6230ICARD_SECTOR / 8u];
    uint32_t op = io->op, lba = io->lba, count = io->count, bytes = count * N6230ICARD_SECTOR;

    if (!count || count > N6230ICARD_BATCH || (op != N6230ICARD_READ && op != N6230ICARD_WRITE))
        return EINVAL;
    if (op == N6230ICARD_WRITE) {
        burst_copy(batch, buffer, bytes);
        return card_write(c, lba, count, batch) ? errno : 0;
    }
    if (card_read(c, lba, count, batch))
        return errno;
    burst_copy(buffer, batch, bytes);
    return 0;
}

void card_worker(const char *dir, volatile struct n6230icard_io *io, volatile void *buffer,
                 const volatile sig_atomic_t *stop, const volatile sig_atomic_t *halted,
                 const volatile sig_atomic_t *clean, void (*notice)(const char *kind, const char *text))
{
    struct card_store *c = folder_open(dir, notice);
    uint64_t last = mono_ms(), written = 0, changed = 0;
    bool full = false;
    int watch = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);

    if (watch >= 0)
        watch_tree(watch, dir, 0);
    if (!*stop) {
        io->sectors = c ? N6230ICARD_SECTORS : 0;
        __sync_synchronize();
        io->ready = 1;
    }
    while (c && !*stop) {
        uint32_t seq = io->request;
        uint64_t now = mono_ms();

        if (seq != io->response) {
            __sync_synchronize();
            int write = io->op == N6230ICARD_WRITE, error = request(c, io, buffer);

            if (error)
                printf("card: %s of %u at %u: %s\n", write ? "write" : "read", io->count, io->lba, strerror(error));
            if (*stop)
                break;
            io->error = (uint32_t)error;
            __sync_synchronize();
            io->response = seq;
            last = now;
            if (write)
                written = now;
            if ((error == ENOSPC || error == EFBIG) && !full) {
                full = true;
                notice(PROBLEM, error == ENOSPC ? "Can't write to memory card.\nThe drive is full." :
                                                  "Too many card changes.\nRestart phone to save them.");
            }
            continue;
        }
        if (*halted)                        // the phone is being stopped: its silence says nothing more
            written = 0;
        if (written && now - written >= MARK_MS) {
            if (card_mark(c))
                printf("card: the journal's mark: %s\n", strerror(errno));
            written = 0;
        }
        if (now - last >= IDLE_MS && watch_changed(watch))
            changed = now;
        if (changed && now - changed >= SETTLE_MS) {
            notice(PROBLEM, "Memory card changed.\nRestart phone to see it.");
            changed = 0;
        }
        usleep(now - last < IDLE_MS ? 100u : 2000u);
    }
    // After a stop in the middle, what the phone wrote since the last mark may be half an update: it is dropped
    if (c && *clean && card_mark(c))
        printf("card: the journal's mark: %s\n", strerror(errno));
    if (c && card_commit(c)) {
        int error = errno;

        printf("card: not written back: %s; the changes are kept for the next start\n", strerror(error));
        notice(PROBLEM, not_written(error));
    } else if (c && card_left_out(c)) {
        notice(PROBLEM, LEFT_OUT);
    }
    card_close(c);
}
