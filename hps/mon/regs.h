// SPDX-License-Identifier: GPL-3.0-or-later
// The registers' stored values (g_regs) and where the blocks lie, for the device models.
#ifndef N6230I_REGS_H
#define N6230I_REGS_H

#include "dev.h"

// offsets from REGS
#define REGS        0x0C300000u
#define R_MIF0      0x05500u
#define R_MIF1      0x45500u
#define R_CTSI      0x48000u
#define R_PUP       0x48200u
#define R_UIF       0x48400u
#define R_ACCIF     0x48500u
#define R_BRAIN     0xA0000u
#define R_SDMA      0xA3000u
#define R_MMC       0xC8000u
#define R_DIF       0xCB000u

#define CCR         0x10u               // BRAIN: the clocks
#define SSR1        0x50u
#define DRSR        0x90u               // BRAIN: four bits for each system DMA channel, the block it serves

// a system DMA channel
#define SDMA_CONTROL    0x08u
#define SDMA_START      2u
#define SDMA_FROM       0x14u
#define SDMA_FROM_STEP  0x18u
#define SDMA_FROM_SIZE  0x1Cu
#define SDMA_TO         0x20u
#define SDMA_TO_STEP    0x24u
#define SDMA_TO_SIZE    0x28u
#define SDMA_COUNT      0x2Cu           // less one

static inline uint32_t rd(const uint8_t *p, unsigned size)
{
    return size == 4 ? *(const uint32_t *)p : size == 2 ? *(const uint16_t *)p : *p;
}

static inline void wr(uint8_t *p, unsigned size, uint32_t v)
{
    if (size == 4)
        *(uint32_t *)p = v;
    else if (size == 2)
        *(uint16_t *)p = (uint16_t)v;
    else
        *p = (uint8_t)v;
}

static inline uint32_t get16(uint32_t o) { return *(uint16_t *)(g_regs + o); }
static inline uint32_t get32(uint32_t o) { return *(uint32_t *)(g_regs + o); }
static inline void set16(uint32_t o, uint32_t v) { *(uint16_t *)(g_regs + o) = (uint16_t)v; }
static inline void set32(uint32_t o, uint32_t v) { *(uint32_t *)(g_regs + o) = v; }

#endif
