// SPDX-License-Identifier: GPL-3.0-or-later
// Load and store emulation for the phone's ARM925T (ldst.c).
#ifndef N6230I_LDST_H
#define N6230I_LDST_H

#include <stdint.h>

enum { LDST_DONE = 1, LDST_FAULT = 2, LDST_UNSUP = 3 };

struct ldst_ops {
    uint32_t (*get_reg)(unsigned mode, unsigned n);
    void (*set_reg)(unsigned mode, unsigned n, uint32_t v);
    // always aligned; nonzero: nothing is there
    uint32_t (*mem)(uint32_t va, unsigned size, int write, uint32_t *data);
};

// On LDST_DONE the registers are set and *next_pc is where the phone goes on
int ldst_exec(uint32_t insn, int thumb, uint32_t pc, uint32_t cpsr, const struct ldst_ops *ops, uint32_t *next_pc);

#endif
