// SPDX-License-Identifier: GPL-3.0-or-later
// Physical memory: the phone's window mapped once, everything else a page at a time.
#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include "ctl.h"

static int g_memfd = -1;
uint8_t *g_win;

int mem_open(void)
{
    if (g_memfd < 0 && (g_memfd = open("/dev/mem", O_RDWR | O_SYNC)) < 0) {
        perror("/dev/mem");
        return -1;
    }
    if (!g_win) {
        void *p = mmap(NULL, PL_WIN_END - MON_WIN_PA, PROT_READ | PROT_WRITE, MAP_SHARED, g_memfd, MON_WIN_PA);
        if (p == MAP_FAILED) {
            perror("mmap");
            return -1;
        }
        g_win = p;
    }
    return 0;
}

static volatile uint32_t *pa_word(uint32_t pa)          // NULL if it cannot be mapped
{
    static uint32_t page[8];
    static uint8_t *at[8];
    static unsigned next;

    if (mem_open())
        return NULL;
    if (pa >= MON_WIN_PA && pa < PL_WIN_END)
        return (volatile uint32_t *)(g_win + (pa - MON_WIN_PA));
    for (unsigned i = 0; i < 8; i++)
        if (at[i] && page[i] == (pa & ~0xFFFu))
            return (volatile uint32_t *)(at[i] + (pa & 0xFFCu));
    void *p = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, g_memfd, pa & ~0xFFFu);
    if (p == MAP_FAILED)
        return NULL;
    unsigned i = next++ % 8;
    if (at[i])
        munmap(at[i], 0x1000);
    at[i] = p;
    page[i] = pa & ~0xFFFu;
    return (volatile uint32_t *)(at[i] + (pa & 0xFFCu));
}

// a failed map reads as all ones, which cpu1.c takes as unknown
uint32_t mrd(uint32_t pa)
{
    volatile uint32_t *p = pa_word(pa);
    return p ? *p : 0xFFFFFFFFu;
}

int mwr(uint32_t pa, uint32_t v)
{
    volatile uint32_t *p = pa_word(pa);
    if (!p)
        return -1;
    *p = v;
    return 0;
}

void ddr_read(void *d, uint32_t pa, uint32_t n)
{
    const volatile uint32_t *s = (const volatile uint32_t *)(g_win + (pa - MON_WIN_PA));
    for (uint32_t i = 0; i < n / 4; i++)
        ((uint32_t *)d)[i] = s[i];
}

void ddr_write(uint32_t pa, const void *s, uint32_t n)
{
    volatile uint32_t *d = (volatile uint32_t *)(g_win + (pa - MON_WIN_PA));
    for (uint32_t i = 0; i < n / 4; i++)
        d[i] = ((const uint32_t *)s)[i];
}

void ddr_fill(uint32_t pa, uint32_t n, uint32_t v)
{
    for (uint32_t i = 0; i < n; i += 4)
        mwr(pa + i, v);
}
