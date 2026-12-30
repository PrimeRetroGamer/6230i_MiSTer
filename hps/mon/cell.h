// SPDX-License-Identifier: GPL-3.0-or-later
// The one cell of the test network, as net.c and gprs.c both describe it
#ifndef N6230I_CELL_H
#define N6230I_CELL_H

#define HYPERFRAME  2715648u                // frames
#define BLOCK       23u                     // octets
#define ARFCN       62u                     // the carrier
#define BSIC        0x0Du
#define TSC         (BSIC & 7u)             // the training sequence
#define LAI         0x00, 0xF1, 0x10, 0x00, 0x01    // 001/01, area 1

#endif
