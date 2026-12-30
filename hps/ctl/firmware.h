// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef N6230I_FIRMWARE_H
#define N6230I_FIRMWARE_H

#include "../common/n6230i_platform.h"

// pack.bin: the language pack's blocks of the OneNAND, and the layout's
#define PACK_SIZE   ((PL_NAND_PACK_BLOCKS + 1u) * PL_NAND_BLOCK)

// Make nor.bin, pack.bin and content.bin in `dir` from the three files of the RM-72 03.89 package there: the phone's
// program, a language pack and its content pack (.ucp_x). NULL, or what to tell the user
const char *firmware_make(const char *dir);

#endif
