// SPDX-License-Identifier: GPL-3.0-or-later
// What the card store's parts share: card_store.c (the card the phone sees), card_log.c (the journal of its writes) and
// card_save.c (their way back into the folder)
#ifndef N6230I_CARD_INT_H
#define N6230I_CARD_INT_H

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/stat.h>
#include "card_store.h"
#include "n6230i_fat.h"

#define SECTOR N6230ICARD_SECTOR
#define SECTORS N6230ICARD_SECTORS
#define FAT_SECTORS N6230I_FAT_SECTORS
#define FAT_LBA N6230I_FAT_LBA
#define ROOT_SECTORS N6230I_ROOT_SECTORS
#define ROOT_LBA N6230I_ROOT_LBA
#define DATA_LBA N6230I_DATA_LBA
#define MAX_BATCH N6230ICARD_BATCH
#define CLUSTER (N6230I_CLUSTER_SECTORS * SECTOR)
#define DATA_CLUSTERS N6230I_CLUSTERS
#define CHAIN_END 0xFFF8u
#define PAGE 2048u
#define LOG_PAGE 1024u
#define MAX_ENTRIES 32768u
#define MAX_DEPTH 16
#define STATE_DIR ".n6230i-storage"
#define JOURNAL "pending"
#define LOG_LIMIT ((uint64_t)SECTORS * SECTOR * 2u)
#define HOST_MARGIN (128ull << 20)     // of the host's space, never used by the card
#define STAGE_MARGIN (16ull << 20)     // ... and what a write-back leaves, for the save of the phone itself
#define HOST_CLUSTER (128u << 10)     // what the end of a file takes up at most
#define HASH_START UINT64_C(14695981039346656037)

struct source {
    struct n6230i_entry fat;
    uint64_t modified;      // card_modified
    bool written;           // counted in rewritten
};

struct extent {
    uint32_t lba, blocks;
    size_t index;
};

struct card_store {
    int root, state, log, cached_fd;
    dev_t device;
    size_t cached_index;
    struct source *src;
    size_t n, cap;
    struct extent *extents;
    size_t extent_count;
    uint8_t **meta;
    uint64_t **latest;
    uint64_t begin, end, marked;        // journal offsets: its first record, its end, and the end of its last mark
    uint64_t space_free, space_end;     // the host's free bytes when last looked at, and the journal's end then
    bool space_known;
    uint64_t rewritten;     // the size of the folder's files the phone has written into: the write-back makes each anew
    unsigned left_out;      // entries the last write-back left on the card (card_left_out)
    int unsaved;            // card_unsaved
    bool replay;            // opened with the last session's journal, as the folder was then
    bool planned;           // a write-back has begun: it can only be finished
    bool poisoned, writable;
};

struct log_record { uint32_t lba, count, checksum; };

static inline int fail(int error)
{
    errno = error;
    return -1;
}

static inline uint32_t le(const uint8_t *p, unsigned bytes)
{
    uint32_t value = 0;
    while (bytes)
        value = (value << 8) | p[--bytes];
    return value;
}

// card_store.c
int card_io(int fd, void *data, size_t bytes, uint64_t pos, int output);
uint64_t card_hash(uint64_t value, const void *data, size_t n);
bool card_name_ok(const char *name);
int card_parent(int root, const char *path, char name[200]);
uint64_t card_modified(const struct stat *st);
bool card_same(const struct stat *st, const struct source *was);
int card_source_order(const void *av, const void *bv);
int card_source_add(struct card_store *c, const struct source *s);
int card_host_free(int fd, uint64_t *bytes);
uint64_t card_first_written(struct card_store *c, uint32_t lba, uint32_t count, bool note);
size_t card_first_extent(const struct card_store *c, uint32_t lba);
int card_request_ok(uint32_t lba, uint32_t count);

// card_log.c
uint64_t card_position(const struct card_store *c, uint32_t lba);
int card_log_open(struct card_store *c);
int card_log_start(struct card_store *c);
int card_log_load(struct card_store *c);

// card_save.c
int card_finish(struct card_store *c);

#endif
