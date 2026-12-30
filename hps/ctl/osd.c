// SPDX-License-Identifier: GPL-3.0-or-later
// What the controller says: lines in its log, small files, and messages on the MiSTer's screen.
#include <stdarg.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include "ctl.h"

uint64_t mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

void say(const char *fmt, ...)
{
    uint64_t t = mono_ms();
    va_list ap;
    printf("[%5u.%03u] ", (unsigned)(t / 1000u), (unsigned)(t % 1000u));
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

// a small file, whole or not at all
void put_file(const char *path, const char *text)
{
    char tmp[96];
    snprintf(tmp, sizeof tmp, "%s.%d.tmp", path, (int)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f)
        return;
    fputs(text, f);
    if (fclose(f) || rename(tmp, path))
        unlink(tmp);
}

// kind: "info <ms>" (a message box) or "note <ms>" (small, in the corner)
void osd(const char *kind, const char *text)
{
    char b[256];

    snprintf(b, sizeof b, "%s\n%s", kind, text);
    put_file(F_INFO, b);
}
