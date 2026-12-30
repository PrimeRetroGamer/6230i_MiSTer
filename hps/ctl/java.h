// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef N6230I_JAVA_H
#define N6230I_JAVA_H

#include <stdint.h>

struct java {
    char name[31];          // its folder on the phone: letters, digits, - and _
    char title[28];         // the file's name for the MiSTer's message box (27 a line), "..." at the end if it is long
    uint8_t *pack;          // the caller frees it
    uint32_t size;
};

// Make a pack of a .jar, or of a .jad with its .jar beside it. NULL, or why not
const char *java_pack(const char *path, struct java *j);

#endif
