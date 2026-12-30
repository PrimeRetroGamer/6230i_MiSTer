/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The monitor image: loaded at PL_MON_BASE, linked where the monitor maps it (build.sh runs this file through the C
   preprocessor). start.S runs position independent until the MMU is on. The mode stacks sit at the megabyte's top. */
#include "n6230i_platform.h"
#define MON_VA MON_VA_OF(PL_MON_BASE)
ENTRY(_start)
SECTIONS
{
    . = MON_VA;
    .text : { *(.text.start) *(.text.vectors) *(.text*) }
    .rodata : { *(.rodata*) }
    .data : ALIGN(8) { *(.data*) }
    .bss (NOLOAD) : ALIGN(8) { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; }
    ASSERT(__bss_end <= MON_VA + 0xC0000, "monitor image overlaps its stacks")
    __fiq_top = MON_VA + 0xC8000;
    __und_top = MON_VA + 0xD8000;
    __irq_top = MON_VA + 0xE8000;
    __abt_top = MON_VA + 0xF8000;
    __svc_top = MON_VA + 0x100000;
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.attributes) *(.comment) }
}
