// SPDX-License-Identifier: GPL-3.0-or-later
// The memory card's FAT16 volume from a folder listing (n6230i_fat.c).
#ifndef N6230I_FAT_H
#define N6230I_FAT_H

#include <stdint.h>
#include "../common/n6230i_card.h"

struct n6230i_entry {
    char path[200];
    uint32_t size;
    uint8_t is_dir;
    uint8_t read_only;
};

struct n6230i_sink {
    int (*write)(void *ctx, uint64_t off, const void *buf, uint32_t len);
    void *ctx;
};

struct n6230i_src_ops {
    int (*count)(void *src);
    const struct n6230i_entry *(*entry)(void *src, int idx);
};

struct n6230i_report {
    uint32_t files;
    uint32_t dirs;
    uint32_t clusters;
    int error;              // an errno: ENFILE too many names in the top folder, EFBIG too much for the card
    char err[96];
};

// Writes the volume's metadata to the sink at card byte offsets. Other sectors are zero or come from file data:
// map_file gets each file's card offset (its clusters are one run). volume_id is the boot sector's serial.
int n6230i_fat_folder(const struct n6230i_src_ops *ops, void *src, const struct n6230i_sink *sink,
                     int (*map_file)(void *, int, uint64_t), uint32_t volume_id, struct n6230i_report *rep);
// it can be a long name: UTF-8, up to 255 UTF-16 units, none of the signs FAT forbids
int n6230i_fat_name_ok(const char *name);
uint8_t n6230i_fat_lfn_sum(const uint8_t name11[11]);

#endif
