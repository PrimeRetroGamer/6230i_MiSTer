// SPDX-License-Identifier: GPL-3.0-or-later
// The firmware's CP15 instructions, which the Cortex-A9 lacks or must not run for the phone (patch.c).
#ifndef N6230I_PATCH_H
#define N6230I_PATCH_H

#include <stdint.h>

#define PATCH_TRAP(i)   (0xE7F000F0u | ((i) & 0xFF0u) << 4 | ((i) & 0xFu))      // UDF: undefined for good
#define PATCH_IS(w)     (((w) & 0xFFFF00F0u) == 0xE7F000F0u)
#define PATCH_INDEX(w)  (((w) >> 4 & 0xFF0u) | ((w) & 0xFu))

#define PROGRAM_SUM 0x170u              // a halfword: the sum of the program's
#define CODE_END    0x8E5B6Cu           // the phone's code; below it only CP15 instructions look like one

int patch_nor(uint8_t *nor);            // patches the image in place; how many instructions became traps, or -1
void patch_reset(void);
// runs the original of trap i on the phone's register; 1 when the caller must make new code visible (clean the data
// cache, empty the instruction cache), -1 for an index that was never given out
int patch_run(uint32_t i, uint32_t *reg);
unsigned patch_reg(uint32_t i);         // which register that is

#endif
