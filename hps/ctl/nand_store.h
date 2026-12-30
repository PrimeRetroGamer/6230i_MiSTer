// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef N6230I_NAND_STORE_H
#define N6230I_NAND_STORE_H

#include <stdint.h>

// nand_recover's results; below 0: the card can't be read or written
enum { NAND_NONE, NAND_READY, NAND_OLDER /* a damaged log set aside */, NAND_LOST /* the image set aside too */ };
// Before loading: finishes an interrupted save, and gives up what is damaged
int nand_recover(const char *path);
// Saves the blocks marked in `dirty`, or all of them where there is no image yet. `settled` is asked once they are
// read: 0 if the phone wrote meanwhile. How many blocks; -1: the marks are as before, errno is EAGAIN if not settled
int nand_commit(const char *path, volatile uint8_t *dirty, void (*read_block)(unsigned, void *), int (*settled)(void));

#endif
