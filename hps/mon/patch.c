// SPDX-License-Identifier: GPL-3.0-or-later
// The firmware's CP15 instructions. The monitor owns the A9's page table and caches (the phone's own table maps every
// address to itself, so there is nothing to translate), which leaves three things to do with each of them: nothing
// (NOP), a constant, or a trap that the monitor answers. They are found by scanning the MCU's code, not from a list of
// addresses.
//
// The firmware checks its own flash at start (0x26D54): the halfword sum of 0x200 up to the address at 0x1FC, against
// the halfword at PROGRAM_SUM. The stored sum is corrected by what the patches change.
#include "patch.h"

#define NOP         0xE1A00000u
#define SITES       64u

// Its delay loop's scale: at start 03.89 times two loops against a 32768 Hz counter and divides by the difference
// (0x146EA). Here that is mostly the time of the counter's own traps: a wild scale, or a division by zero and a reset.
// It gets the scale a real phone's clock gives, about one turn of the loop for each unit.
#define DELAY_DIV   0x14744u            // bl divide
#define DELAY_BL    0xF87EF340u
#define DELAY_980   0x008020F5u         // movs r0, #245; lsls r0, r0, #2

static uint32_t g_site[SITES], g_sites;
static uint32_t g_shadow[16][2];        // CRn, op2: what the phone last wrote

static uint32_t replacement(uint32_t w) // w itself: leave it alone
{
    uint32_t read = w >> 20 & 1u, crn = w >> 16 & 15u, rt = w >> 12 & 15u, op2 = w >> 5 & 7u, crm = w & 15u;

    if ((w & 0xFFE00F10u) != 0xEE000F10u || rt > 12u)       // mcr/mrc p15, 0, always
        return w;
    if (crn == 7 && !read) {
        if (crm == 10 && op2 == 4)      // drain the write buffer: the A9 has it
            return w;
        if ((crm == 5 && op2 < 2) || (crm == 7 && op2 == 0))
            return PATCH_TRAP(0);       // the instruction cache: new code
        return crm == 6 || crm == 10 || crm == 14 ? NOP : w;
    }
    if (crn == 8 && !read)
        return NOP;                     // the table never changes
    if (crn == 15 && read && op2 == 0 && (crm == 2 || crm == 3))
        return 0xE3A00000u | rt << 12;  // the clean loop's counters: mov rt, #0 ends it
    if (crm == 0 && ((op2 < 2 && (crn == 0 || crn == 10)) ||
                     (op2 == 0 && (crn == 1 || crn == 2 || crn == 3 || crn == 5 || crn == 6))))
        return PATCH_TRAP(0);
    return crn == 15 && read && op2 == 0 && (crm == 1 || crm == 4 || crm == 8) ? PATCH_TRAP(0) : w;
}

int patch_nor(uint8_t *nor)
{
    uint32_t *w = (uint32_t *)nor, last = w[0x1FC / 4], at, new, sum = 0;

    g_sites = 0;
    for (at = 0; at < CODE_END; at += 4) {
        uint32_t old = w[at / 4];

        if (at == DELAY_DIV && old == DELAY_BL)
            new = DELAY_980;
        else if (old >> 24 != 0xEEu || (new = replacement(old)) == old)
            continue;
        if (new == PATCH_TRAP(0)) {
            if (g_sites == SITES)
                return -1;
            g_site[g_sites] = old;
            new = PATCH_TRAP(g_sites);
            g_sites++;
        }
        w[at / 4] = new;
        if (at >= 0x200u && at <= last)
            sum += (new & 0xFFFFu) + (new >> 16) - (old & 0xFFFFu) - (old >> 16);
    }
    *(uint16_t *)(nor + PROGRAM_SUM) += (uint16_t)sum;
    return (int)g_sites;
}

void patch_reset(void)
{
    for (unsigned k = 0; k < 16; k++)
        g_shadow[k][0] = g_shadow[k][1] = 0;
    g_shadow[0][0] = 0x54029252u;       // the TI925T
    g_shadow[1][0] = 0x70u;
}

unsigned patch_reg(uint32_t i) { return i < g_sites ? g_site[i] >> 12 & 15u : 0u; }

int patch_run(uint32_t i, uint32_t *reg)
{
    uint32_t w, crn, op2;

    if (i >= g_sites)
        return -1;
    w = g_site[i];
    crn = w >> 16 & 15u;
    op2 = w >> 5 & 7u;
    if (crn == 7)
        return 1;
    if (w >> 20 & 1u)
        *reg = crn == 15 || op2 > 1 ? 0u : g_shadow[crn][op2];
    else if (crn && op2 < 2)
        g_shadow[crn][op2] = *reg;
    return 0;
}
