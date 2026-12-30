// SPDX-License-Identifier: GPL-3.0-or-later
// The 6230i monitor (bare metal, Cortex-A9 core 1): shared declarations.
#ifndef N6230I_MON_H
#define N6230I_MON_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "../common/n6230i_platform.h"
#include "../common/n6230i_status.h"
#include "dev.h"

#define ST          ((volatile struct n6230ist *)MON_VA_OF(PL_STATUS_BASE))
#define PERIPH(pa)  ((pa) - 0xFFF00000u + MON_PERIPH_VA)
#define GT_PER_MS   (PL_GTIMER_HZ / 1000u)

static inline uint32_t rd32(uint32_t a) { return *(volatile uint32_t *)a; }
static inline void wr32(uint32_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline void dsb(void) { __asm__ volatile("dsb" : : : "memory"); }
static inline void isb(void) { __asm__ volatile("isb" : : : "memory"); }
#define MRC15(op1, crn, crm, op2) ({ uint32_t _v; \
    __asm__ volatile("mrc p15, " #op1 ", %0, c" #crn ", c" #crm ", " #op2 : "=r"(_v)); _v; })
#define MCR15(op1, crn, crm, op2, v) \
    __asm__ volatile("mcr p15, " #op1 ", %0, c" #crn ", c" #crm ", " #op2 : : "r"((uint32_t)(v)) : "memory")

// The page table's entries (ARM short descriptors), all in domain 0. The phone runs at PL1 too
#define SECT        0x2u                    // a megabyte
#define SECT_XN     0x10u
#define PAGE        0x2u                    // 4 KB
#define PAGE_XN     0x1u
#define TABLE       0x1u                    // a megabyte in pages
#define SECT_RW     0x400u
#define SECT_RO     0x8400u
#define PAGE_RW     0x10u
#define PAGE_RO     0x210u
#define MEM_ONC     0x4004u                 // sections: normal memory, inner write-back, outer non-cacheable
#define MEM_OWB     0x5004u                 // inner and outer write-back (the L2)
#define MEM_NC      0x1000u                 // non-cacheable
#define MEM_DEV     0x4u                    // a shareable device
#define PAGE_OWB    0x144u                  // MEM_OWB for a page

// what a stub saves (vectors.S); lr is the exception's own link register
struct frame {
    uint32_t spsr;
    uint32_t pad;
    uint32_t r[13];
    uint32_t lr;
};
enum { TRAP_RESUME = 0, TRAP_FORWARD = 1 };
enum { MODE_USR = 0x10, MODE_FIQ = 0x11, MODE_IRQ = 0x12, MODE_SVC = 0x13, MODE_ABT = 0x17, MODE_UND = 0x1B,
       MODE_SYS = 0x1F };
enum { PSR_T = 0x20, PSR_F = 0x40, PSR_I = 0x80 };

// start.S, vectors.S
void dcache_clean_all(void);
void dcache_clean_inv_all(void);
extern char vectors[];
void bank_get(uint32_t mode, uint32_t r[7]);            // r8-r12, sp and lr of another mode
void bank_put(uint32_t mode, const uint32_t r[7]);
void exc_bank(uint32_t mode, uint32_t lr, uint32_t spsr);
void __attribute__((noreturn)) guest_enter(uint32_t pc, uint32_t cpsr);

// log.c
void log_init(void);
uint64_t gtime(void);

// main.c
extern uint32_t g_count[N6230IT_N], g_guest_pc, g_guest_cpsr;
void icache_sync(void);
void tlb_flush(void);
void timer_arm(uint64_t next);              // the tick at phone time `next`, or in a millisecond
int  tick_due(void);
void mon_tick(void);
void irq_line_pend(void);                   // the phone's interrupt, for when it unmasks them
void time_update(void);
void sleep_wait(uint64_t until);            // until an interrupt, at phone time `until` at the latest
void __attribute__((noreturn)) park(uint32_t reason);
void __attribute__((noreturn)) mon_fatal(uint32_t kind, uint32_t pc, uint32_t cpsr, uint32_t at, uint32_t status,
                                         uint32_t lr);

// guest.c
void __attribute__((noreturn)) guest_boot(void);
void guest_map(volatile uint32_t *tt);      // the phone's megabytes of the page table
uint32_t deliver(struct frame *f, int from_irq);
void guest_map_pack(void);                  // PL_PACK_GPA

// install.c
void install_tick(void);
int install_running(void);
int install_trap(uint32_t *pc, uint32_t (*get)(unsigned), void (*set)(unsigned, uint32_t));

// limit.c
void limit_init(void);
void limit_in(void);
void limit_out(void);
void limit_tick(void);
uint64_t limit_sleep(void);
uint64_t limit_next(void);

// present.c
void present_reset(void);
void present_tick(void);

// n6230ist.fault[0]
enum { FK_UND = 1, FK_PABT, FK_DABT, FK_FIQ, FK_EMUL, FK_UNMAPPED, FK_BOOT };

#endif
