@ SPDX-License-Identifier: GPL-3.0-or-later
@ Monitor entry on core 1, and the L1 data cache routines.
.syntax unified
.arm
#include "../common/n6230i_platform.h"

@ first-level section entries for the boot table: domain 0, PL1 only
@ SECT_WB_OWB: normal memory, inner and outer write-back (a comment on its line would end up in the macro)
#define SECT_WB_OWB     0x5406
#define SECT_XN         0x10

.section .text.start,"ax"

@ Core 1 comes out of reset here, at PL_MON_BASE, with the MMU off; the image is linked at MON_VA_OF(PL_MON_BASE).
@ Only PC-relative code until the jump to va_entry.
.globl _start
_start:
    cpsid   aif, #0x13
    @ SCTLR: MMU, alignment checks, D-cache, SWP, branch prediction, I-cache, high vectors, big endian, TEX remap,
    @ access flag and Thumb exceptions off, whatever Linux left
    mrc     p15, 0, r0, c1, c0, 0
    ldr     r1, =0x72003C07
    bic     r0, r0, r1
    mcr     p15, 0, r0, c1, c0, 0
    isb
    mov     r0, #0
    mcr     p15, 0, r0, c7, c5, 0       @ I-cache, branch predictor, TLB
    mcr     p15, 0, r0, c7, c5, 6
    mcr     p15, 0, r0, c8, c7, 0
    dsb
    isb
    bl      dcache_inval_all
    @ ACTLR: out of SMP (no cache or TLB maintenance broadcast to and from Linux's core), prefetch hints off
    mrc     p15, 0, r0, c1, c0, 1
    bic     r0, r0, #0x47
    mcr     p15, 0, r0, c1, c0, 1
    mov     r0, #0
    mcr     p15, 0, r0, c1, c0, 2       @ CPACR: no VFP; an ARM925T has none
    isb

    @ The L2's lines of the image and the tables are an earlier run's: dropped before the MMU is on. From then on both
    @ have one cache setting for good. If it changed later, a line could be read back older than it was written.
    ldr     r0, =PL_L2C_PA
    ldr     r1, =PL_MON_BASE
    ldr     r2, =PL_SHARED_BASE
1:  str     r1, [r0, #0x770]            @ invalidate by address
    add     r1, r1, #32
    cmp     r1, r2
    blo     1b
    mov     r1, #0
    str     r1, [r0, #0x730]            @ sync
    dsb

    @ the boot table at PL_TT_BASE: the image's megabyte at its load address and at its linked address, and the
    @ table's own at its window address (main.c map_window then maps everything)
    ldr     r4, =PL_TT_BASE
    add     r1, r4, #0x4000
    mov     r0, r4
    mov     r2, #0
1:  str     r2, [r0], #4
    cmp     r0, r1
    blo     1b
    ldr     r2, =PL_MON_BASE + SECT_WB_OWB
    ldr     r3, =PL_MON_BASE >> 20
    str     r2, [r4, r3, lsl #2]
    ldr     r3, =MON_VA_OF(PL_MON_BASE) >> 20
    str     r2, [r4, r3, lsl #2]
    ldr     r2, =PL_TT_BASE + SECT_WB_OWB + SECT_XN
    ldr     r3, =MON_VA_OF(PL_TT_BASE) >> 20
    str     r2, [r4, r3, lsl #2]
    dsb

    mov     r0, #1
    mcr     p15, 0, r0, c3, c0, 0       @ DACR: domain 0 Client
    mov     r0, #0
    mcr     p15, 0, r0, c2, c0, 2       @ TTBCR: TTBR0 translates everything
    mcr     p15, 0, r0, c13, c0, 1      @ CONTEXTIDR
    orr     r0, r4, #0x48               @ TTBR0: the walk reads inner and outer write-back: an L1 clean is enough
    mcr     p15, 0, r0, c2, c0, 0
    isb
    mrc     p15, 0, r0, c1, c0, 0
    @ MMU, alignment checks (guest.c makes ARMv4T's rotated loads), D-cache, SWP, branch prediction, I-cache
    ldr     r1, =0x1C07
    orr     r0, r0, r1
    dsb
    mcr     p15, 0, r0, c1, c0, 0
    isb
    ldr     pc, =va_entry
.ltorg

va_entry:
    ldr     r0, =vectors
    mcr     p15, 0, r0, c12, c0, 0      @ VBAR
    isb
    cps     #0x1B
    ldr     sp, =__und_top
    cps     #0x17
    ldr     sp, =__abt_top
    cps     #0x12
    ldr     sp, =__irq_top
    cps     #0x11
    ldr     sp, =__fiq_top
    cps     #0x13
    ldr     sp, =__svc_top
    ldr     r0, =__bss_start
    ldr     r1, =__bss_end
    mov     r2, #0
3:  cmp     r0, r1
    strlo   r2, [r0], #4
    blo     3b
    bl      mon_main
4:  wfe
    b       4b
.ltorg

@ The A9's L1 data cache: 32 KB, 4 ways of 256 sets, 32-byte lines; one operation by set and way on every line
.macro DCSW name, insn
.globl \name
\name:
    mov     r1, #0
1:  mov     r2, #0
2:  mov     r3, r1, lsl #30
    orr     r3, r3, r2, lsl #5
    \insn
    add     r2, r2, #1
    cmp     r2, #256
    blt     2b
    add     r1, r1, #1
    cmp     r1, #4
    blt     1b
    dsb
    bx      lr
.endm

DCSW dcache_inval_all, "mcr p15, 0, r3, c7, c6, 2"
DCSW dcache_clean_all, "mcr p15, 0, r3, c7, c10, 2"
DCSW dcache_clean_inv_all, "mcr p15, 0, r3, c7, c14, 2"
