// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef N6230I_VOLUME_H
#define N6230I_VOLUME_H

#include <stdint.h>

// One chunk of a pack, by its tag in hex: the files of its folder one after the other, which is the chunk as the
// phone's own programs know it. `v` is the pack's FAT12 volume. NULL: there is none; else to be freed
uint8_t *volume_chunk(const uint8_t *v, uint32_t size, const char *tag, uint32_t *n);

#endif
