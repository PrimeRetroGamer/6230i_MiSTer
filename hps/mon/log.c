// SPDX-License-Identifier: GPL-3.0-or-later
// The monitor's text log: a ring in DDR (struct n6230ilog) that n6230ictl reads. It is mapped non-cacheable, so every
// line is in DDR as soon as it is written.
#include "mon.h"

#define LOG ((volatile struct n6230ilog *)MON_VA_OF(PL_LOG_BASE))
#define LOG_DATA (PL_LOG_SIZE - sizeof(struct n6230ilog))

uint64_t gtime(void)
{
    uint32_t hi, lo, hi2;

    do {
        hi = rd32(PERIPH(PL_GTIMER_PA) + 4u);
        lo = rd32(PERIPH(PL_GTIMER_PA));
        hi2 = rd32(PERIPH(PL_GTIMER_PA) + 4u);
    } while (hi != hi2);
    return (uint64_t)hi << 32 | lo;
}

void log_init(void)
{
    LOG->size = LOG_DATA;
    LOG->head = 0;
    dsb();
    LOG->magic = N6230ILOG_MAGIC;
}

static int put_num(char *b, int cap, int n, uint32_t v, unsigned base, int width, char pad)
{
    char t[12];
    int k = 0;

    do {
        t[k++] = "0123456789abcdef"[v % base];
        v /= base;
    } while (v);
    while (k < width && k < (int)sizeof t)
        t[k++] = pad;
    while (k--)
        if (n < cap)
            b[n++] = t[k];
    return n;
}

// %x %u %d %c %s, with a width and 0 padding; every number is 32 bits
void mlog(const char *f, ...)
{
    char b[200];
    int n = 0, cap = (int)sizeof b - 1;
    va_list ap;
    uint64_t t = gtime() / GT_PER_MS;
    uint32_t head = LOG->head;

    n = put_num(b, cap, n, (uint32_t)(t / 1000u), 10, 5, ' ');
    b[n++] = '.';
    n = put_num(b, cap, n, (uint32_t)(t % 1000u), 10, 3, '0');
    b[n++] = ' ';
    va_start(ap, f);
    for (; *f && n < cap; f++) {
        char pad = ' ';
        int width = 0;

        if (*f != '%') {
            b[n++] = *f;
            continue;
        }
        f++;
        if (*f == '0')
            pad = *f++;
        while (*f >= '0' && *f <= '9')
            width = width * 10 + (*f++ - '0');
        if (*f == 'u') {
            n = put_num(b, cap, n, va_arg(ap, uint32_t), 10, width, pad);
        } else if (*f == 'd') {
            int32_t v = va_arg(ap, int32_t);

            if (v < 0 && n < cap)
                b[n++] = '-';
            n = put_num(b, cap, n, v < 0 ? 0u - (uint32_t)v : (uint32_t)v, 10, width, pad);
        } else if (*f == 'x') {
            n = put_num(b, cap, n, va_arg(ap, uint32_t), 16, width, pad);
        } else if (*f == 'c') {
            b[n++] = (char)va_arg(ap, uint32_t);
        } else if (*f == 's') {
            for (const char *s = va_arg(ap, const char *); *s && n < cap; s++)
                b[n++] = *s;
        } else {
            break;
        }
    }
    va_end(ap);
    b[n++] = '\n';
    for (int i = 0; i < n; i++)
        LOG->data[(head + (uint32_t)i) % LOG_DATA] = b[i];
    dsb();
    LOG->head = head + (uint32_t)n;
}
