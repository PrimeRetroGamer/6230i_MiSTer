@ SPDX-License-Identifier: GPL-3.0-or-later
@ Exception entry while the phone runs (VBAR). A stub saves the phone's registers on the monitor's stack and calls the C
@ handler, which returns what to do next:
@   TRAP_RESUME      go where the frame says (back to the phone, or into its interrupt vector: guest.c deliver)
@   TRAP_FORWARD     an IRQ that is the phone's own: enter its vector with lr and SPSR as the exception left them
@ The phone never runs in Undefined or Abort mode, so their sp and lr are the monitor's to use; the IRQ mode's sp is the
@ phone's and waits in a thread ID register, which an ARM925T does not have. Frame: {spsr, pad, r0-r12, lr}.
.syntax unified
.arm

.section .text.vectors,"ax"
.balign 32
.globl vectors
vectors:
    b       .
    b       und_stub
    ldr     pc, phone_swi               @ SWI is always the phone's own
    b       pabt_stub
    b       dabt_stub
    b       .
    b       irq_stub
    b       fiq_stub
phone_swi:  .word 0x08
phone_irq:  .word 0x18

.macro STUB name, top, fn
\name:
    ldr     sp, =\top
    push    {r0-r12, lr}
    mrs     r0, spsr
    push    {r0, r1}
    mov     r0, sp
    bl      \fn
    pop     {r1, r2}
    msr     spsr_cxsf, r1
    pop     {r0-r12, lr}
    movs    pc, lr
.ltorg
.endm

STUB und_stub, __und_top, trap_und_c
STUB dabt_stub, __abt_top, trap_dabt_c
STUB pabt_stub, __abt_top, trap_pabt_c

irq_stub:
    mcr     p15, 0, sp, c13, c0, 2
    ldr     sp, =__irq_top
    push    {r0-r12, lr}
    mrs     r0, spsr
    push    {r0, r1}
    mov     r0, sp
    bl      trap_irq_c
    cmp     r0, #1                      @ TRAP_FORWARD
    pop     {r1, r2}
    msr     spsr_cxsf, r1
    pop     {r0-r12, lr}
    mrc     p15, 0, sp, c13, c0, 2
    movsne  pc, lr
    ldr     pc, phone_irq
.ltorg

fiq_stub:                               @ nothing raises one: the phone's fast interrupts are entered by guest.c
    ldr     sp, =__fiq_top
    mov     r0, lr
    mrs     r1, spsr
    bl      trap_fiq_c
    b       .
.ltorg

@ Start the phone at r0 with CPSR r1; every register 0, in every mode
.globl guest_enter
guest_enter:
    mov     r3, #0
    cps     #0x12
    msr     spsr_cxsf, r1
    mov     sp, r3
    mov     lr, r3
    cps     #0x11
    msr     spsr_cxsf, r1
    mov     r8, r3
    mov     r9, r3
    mov     r10, r3
    mov     r11, r3
    mov     r12, r3
    mov     sp, r3
    mov     lr, r3
    cps     #0x1F
    mov     sp, r3
    mov     lr, r3
    cps     #0x13
    msr     spsr_cxsf, r1
    mov     lr, r0
    mov     r0, r3
    mov     r1, r3
    mov     r2, r3
    mov     r4, r3
    mov     r5, r3
    mov     r6, r3
    mov     r7, r3
    mov     r8, r3
    mov     r9, r3
    mov     r10, r3
    mov     r11, r3
    mov     r12, r3
    mov     sp, r3
    movs    pc, lr

.text
@ bank_get(mode, uint32_t[7]): r8-r12, sp and lr of another mode. FIQ has an r12 of its own, so the way back is in r2.
.globl bank_get
bank_get:
    mrs     r2, cpsr
    bic     r3, r2, #0x1F
    orr     r3, r3, r0
    msr     cpsr_c, r3
    stm     r1, {r8-r12}
    str     sp, [r1, #20]
    str     lr, [r1, #24]
    msr     cpsr_c, r2
    bx      lr

@ r8-r12 are written only for FIQ, whose bank is not the caller's
.globl bank_put
bank_put:
    mrs     r2, cpsr
    bic     r3, r2, #0x1F
    orr     r3, r3, r0
    msr     cpsr_c, r3
    cmp     r0, #0x11
    ldmeq   r1, {r8-r12}
    ldr     sp, [r1, #20]
    ldr     lr, [r1, #24]
    msr     cpsr_c, r2
    bx      lr

@ exc_bank(mode, lr, spsr): the link register and SPSR of an exception mode other than the caller's
.globl exc_bank
exc_bank:
    push    {r4, lr}
    mrs     r4, cpsr
    bic     r3, r4, #0x1F
    orr     r3, r3, r0
    msr     cpsr_c, r3
    mov     lr, r1
    msr     spsr_cxsf, r2
    msr     cpsr_c, r4
    pop     {r4, pc}
