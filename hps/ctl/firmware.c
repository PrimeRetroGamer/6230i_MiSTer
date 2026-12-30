// SPDX-License-Identifier: GPL-3.0-or-later AND MPL-2.0
// The firmware as the phone sees it, from Nokia's service package for RM-72.
//
// A package file is a container: A2, the header's length (32 bits, big endian), the header, then records of
//   14 | address (32, big endian) | data sum | length (24, big endian) | header sum | data
// for the program, 2E and a sector from 1000000 on for a language or content pack: a FAT volume (volume.c).
// The program is enciphered from the address at 174 on; the phone's flash controller deciphers it as it is read. The
// cipher's structure and tables were published by the ngfxe project (MPL-2.0, https://github.com/defteame/ngfxe,
// tiku.rs); the code here is our own.
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "firmware.h"
#include "volume.h"
#include "../common/n6230i_files.h"
#include "../common/n6230i_platform.h"

#define PACKAGE_MAX 0x1000000
#define PACKAGE_MARK 0xA2                // a package file's first byte
#define PROGRAM_RECORD 0x14
#define PACK_RECORD 0x2E
#define PACK_BASE   0x1000000u
#define SECTOR      512u
#define PACK_ROOM   (PL_NAND_PACK_BLOCKS * PL_NAND_SECTORS * SECTOR)
#define CONTENT_TAG "_464D414E"         // NAMF, the content pack's one chunk
#define BANK_TAG    "_4D444C53"         // SLDM, the ringtones' instruments: only a language pack has them
#define VERSION_AT  0x8C4D54u

static const uint16_t ENCODE[16] = {
    0x5401, 0x0012, 0x2216, 0x80A8, 0x0010, 0x00A0, 0xF7FF, 0x0080,
    0xD5A9, 0x0212, 0x5400, 0xFFFF, 0x1000, 0x2212, 0x5000, 0x80A0
};
static const uint16_t LINEAR[23] = {
    0xE16C, 0x270B, 0xA21E, 0x0212, 0x3216, 0x775F, 0xAB4F, 0xBB5E, 0xA3BF, 0xA2A6, 0xFF6F, 0xD5ED,
    0xA3BF, 0xFFEF, 0x1212, 0x0080, 0x5401, 0x77F7, 0xFDED, 0xA2B6, 0xD509, 0x2200, 0x5481
};
static const struct { uint32_t mask; uint16_t v; } QUADRATIC[] = {
    { 0x24, 0x0080 }, { 0x48, 0x1000 }, { 0x108, 0x00A0 }, { 0x410, 0x5401 }, { 0x440, 0x80A0 }, { 0x600, 0x2216 },
    { 0x820, 0x5400 }, { 0x840, 0x2212 }, { 0x880, 0x0010 }, { 0x1040, 0xF7FF }, { 0x1800, 0x80A8 }, { 0x2008, 0x0012 },
    { 0x2020, 0x2216 }, { 0x2080, 0x5400 }, { 0x2200, 0xD5A9 }, { 0x4020, 0x80A8 }, { 0x4400, 0x0010 },
    { 0x8010, 0xA5ED }, { 0x8100, 0x1000 }, { 0x10040, 0x5000 }, { 0x10080, 0xD5A9 }, { 0x10100, 0x0212 },
    { 0x10800, 0x0080 }, { 0x20100, 0x5401 },
    { 0x20200, 0x0012 }, { 0x21000, 0x80A0 }, { 0x40080, 0x00A0 }
};

static uint32_t be(const uint8_t *p, int n)
{
    uint32_t v = 0;

    while (n--)
        v = v << 8 | *p++;
    return v;
}

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

// ---- files

static uint8_t *load(const char *dir, const char *name, size_t *n)
{
    char path[512];
    uint8_t *d = NULL;

    *n = 0;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    if (fgetc(f) != PACKAGE_MARK) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    if (size > 5 && size <= PACKAGE_MAX && (d = malloc((size_t)size)) && fread(d, 1, (size_t)size, f) == (size_t)size) {
        *n = (size_t)size;
    } else {
        free(d);
        d = NULL;
    }
    fclose(f);
    return d;
}

static int store(const char *dir, const char *name, const uint8_t *d, size_t n)
{
    char path[512], part[520];

    snprintf(path, sizeof path, "%s/%s", dir, name);
    snprintf(part, sizeof part, "%s.part", path);
    FILE *f = fopen(part, "wb");
    if (!f)
        return -1;
    int bad = fwrite(d, 1, n, f) != n || fflush(f) || fsync(fileno(f));
    bad |= fclose(f);
    if (!bad)
        unlink(path);                       // replace.c says why. Without it, it is made again
    if (bad || rename(part, path)) {
        unlink(part);
        return -1;
    }
    sync();                                 // exFAT keeps the name and the size in memory at fsync
    return 0;
}

// The records of a package file go to `out`, `room` bytes of it, and in `set` which bytes they are, unless that is
// NULL. How far they reach; 0: not a sound package file of this type
static uint32_t unpack(const uint8_t *d, size_t n, uint8_t type, uint8_t *out, uint32_t room, uint8_t *set)
{
    size_t at = 5;
    uint32_t end = 0;

    if (n < 5 || be(d + 1, 4) > n - 5)
        return 0;
    for (at += be(d + 1, 4); at < n;) {
        uint8_t head = 0, data = 0;

        if (n - at < 10 || d[at] != type)
            return 0;
        uint32_t to = be(d + at + 1, 4), size = be(d + at + 6, 3);
        if (type == PACK_RECORD)
            to = to - PACK_BASE < room / SECTOR ? (to - PACK_BASE) * SECTOR : ~0u;
        if (size > n - at - 10 || to > room || size > room - to)
            return 0;
        for (int i = 1; i < 9; i++)
            head += d[at + i];
        for (uint32_t i = 0; i < size; i++)
            data += d[at + 10 + i];
        if ((uint8_t)~head != d[at + 9] || (uint8_t)-data != d[at + 5])
            return 0;
        memcpy(out + to, d + at + 10, size);
        if (set)
            memset(set + to, 1, size);
        if (to + size > end)
            end = to + size;
        at += 10 + size;
    }
    return end;
}

// ---- the program's cipher

static uint16_t pad(uint32_t at)        // what the address adds
{
    uint16_t v = 0;

    for (unsigned i = 0; i < 23; i++)
        if (at >> (i + 1) & 1u)
            v ^= LINEAR[i];
    for (unsigned i = 0; i < sizeof QUADRATIC / sizeof QUADRATIC[0]; i++)
        if ((at & QUADRATIC[i].mask) == QUADRATIC[i].mask)
            v ^= QUADRATIC[i].v;
    return v;
}

// The 16-bit key is the one that fits the stored sum and makes "bx lr" and zero common. Flash
// that the package leaves erased (not in `set`) is not enciphered
static int decipher(uint8_t *nor, const uint8_t *set)
{
    static uint16_t decode[65536];
    static uint32_t count[65536], summed[65536];
    uint32_t from = le32(nor + 0x174), end = le32(nor + 0x178), sum = le32(nor + 0x170) & 0xFFFFu,
             last = le32(nor + 0x1FC);
    uint16_t *w = (uint16_t *)nor;
    uint32_t best = 0, key = 0;

    if (from >= end || end > PL_NOR_DATA || (from & 1u))
        return -1;
    end = (end + 3u) & ~3u;
    if (last == ~0u || last >= end)
        last = end - 1u;
    memset(count, 0, sizeof count);
    memset(summed, 0, sizeof summed);
    for (uint32_t i = 0; i < 65536; i++) {
        uint16_t v = 0;

        for (int b = 0; b < 16; b++)
            if (i >> b & 1u)
                v ^= ENCODE[b];
        decode[v] = (uint16_t)i;
    }
    for (uint32_t at = from; at < end; at += 2) {
        uint16_t v = decode[w[at / 2] ^ pad(at)];

        if (!set[at])
            continue;
        w[at / 2] = v;
        count[v]++;
        if (at < last)
            summed[v]++;
    }
    for (uint32_t k = 0; k < 65536; k++) {
        uint32_t score = count[0x4770 ^ k] + count[k] + 1u, s = 0;

        if (score <= best)
            continue;
        for (uint32_t v = 0; v < 65536; v++)
            s += summed[v] * (v ^ k);
        if ((s & 0xFFFFu) == sum) {
            best = score;
            key = k;
        }
    }
    if (!best)
        return -1;
    for (uint32_t at = from; at < end; at += 2)
        if (set[at])
            w[at / 2] ^= (uint16_t)key;
    return 0;
}

// ---- the language pack

// The phone's OneNAND driver finds a sector by the label in its spare bytes: its number, its partition and how often it
// was written. The pack is partition 1; the layout's block, which Nokia's service tool writes too, says where that is
static void label(uint8_t *spare, uint32_t number)
{
    memset(spare, 0xFF, 16);
    spare[2] = (uint8_t)number;
    spare[3] = (uint8_t)(number >> 8);
    spare[4] = (uint8_t)((number >> 16 & 3u) | 1u << 2 | 1u << 5);
    spare[6] = 1;                       // the block was erased once
    spare[7] = 0;
    spare[15] = 0x18;                   // in use
}

static void pack_build(uint8_t *out, const uint8_t *volume, uint32_t n)
{
    // pool of spares 500-509, two partitions: 411 blocks from 0, 89 from 411
    static const uint8_t LAYOUT[32] = {
        0x01, 0x00, 0xEF, 0xBE, 3, 0, 0, 0, 0xF4, 0x01, 0xFE, 0x01, 2, 0, 0, 0,
        0, 0, 0x9B, 0x01, 0, 0, 0x5A, 0, 0x9B, 0x01, 0x59, 0, 1, 0, 0x64, 0
    };
    uint8_t *layout = out + PL_NAND_PACK_BLOCKS * PL_NAND_BLOCK;

    memset(out, 0xFF, PACK_SIZE);
    for (uint32_t i = 0; i * SECTOR < n; i++) {
        memcpy(out + i * PL_NAND_CELL, volume + i * SECTOR, SECTOR);
        label(out + i * PL_NAND_CELL + SECTOR, i);
    }
    memcpy(layout, LAYOUT, sizeof LAYOUT);
    layout[SECTOR + 14] = 0;
    layout[SECTOR + 15] = 0xAA;
}

// ---- the package

#define UNUSABLE        "Can't use this firmware.\nCheck that all files are\nRM-72 V 03.89."
#define NOT_PREPARED    "Firmware not prepared.\nRestart phone to retry.\nLog: " F_LOG

static const char *failed(const char *text, const char *name, const char *why)     // why goes to the log
{
    printf("firmware: %s: %s\n", name, why);
    return text;
}

struct parts {
    uint8_t *nor, *volume, *content;    // the program, the language pack, the content pack's files
    uint32_t volume_n, content_n;
};

// one package file. Of several language packs, the first by name
static const char *take(struct parts *p, const uint8_t *d, size_t n, const char *name)
{
    uint8_t *out = calloc(1, PL_NOR_SIZE), *set = calloc(1, PL_NOR_SIZE), *chunk;
    const char *why = NULL;
    uint32_t end, size;

    if (!out || !set) {
        why = failed(NOT_PREPARED, name, "out of memory");
    } else if ((end = unpack(d, n, PACK_RECORD, out, PACK_ROOM, NULL)) != 0) {
        if ((chunk = volume_chunk(out, end, CONTENT_TAG, &size)) != NULL) {
            if (p->content) {
                free(chunk);
            } else {
                p->content = chunk;
                p->content_n = size;
            }
        } else if (!(chunk = volume_chunk(out, end, BANK_TAG, &size))) {
            why = failed(UNUSABLE, name, "damaged");
        } else {
            free(chunk);
            if (!p->volume) {
                p->volume = out;
                p->volume_n = end;
                out = NULL;
            }
        }
    } else {
        memset(out, 0xFF, PL_NOR_SIZE);
        if (!unpack(d, n, PROGRAM_RECORD, out, PL_NOR_DATA, set)) {
            why = failed(UNUSABLE, name, "damaged");
        } else if (decipher(out, set) || memcmp(out + VERSION_AT, "V 03.89", 7)) {
            why = failed(UNUSABLE, name, "not RM-72 V 03.89");
        } else if (!p->nor) {
            p->nor = out;
            out = NULL;
        }
    }
    free(out);
    free(set);
    return why;
}

static const char *make(const char *dir, const struct parts *p)
{
    const char *why = NULL;

    if (!p->nor || !p->volume)
        return failed(UNUSABLE, p->nor ? "the language pack" : "the .890 file", "missing");
    if (p->content && p->content_n > PL_PACK_SIZE)
        return failed(UNUSABLE, "the content pack", "too large");
    uint8_t *pack = malloc(PACK_SIZE);
    if (!pack)
        return failed(NOT_PREPARED, "pack.bin", "out of memory");
    pack_build(pack, p->volume, p->volume_n);
    if (p->content && store(dir, "content.bin", p->content, p->content_n))
        why = failed(NOT_PREPARED, "content.bin", "not saved");
    else if (store(dir, "pack.bin", pack, PACK_SIZE))
        why = failed(NOT_PREPARED, "pack.bin", "not saved");
    else if (store(dir, "nor.bin", p->nor, PL_NOR_SIZE))        // last: with it the work is done
        why = failed(NOT_PREPARED, "nor.bin", "not saved");
    free(pack);
    return why;
}

const char *firmware_make(const char *dir)
{
    struct parts p = { 0 };
    const char *why = NULL;
    struct dirent **list = NULL;
    int files = scandir(dir, &list, NULL, alphasort), found = 0;

    for (int i = 0; i < files; i++) {
        size_t n;
        uint8_t *d = why ? NULL : load(dir, list[i]->d_name, &n);

        if (d) {
            found = 1;
            why = take(&p, d, n, list[i]->d_name);
        }
        free(d);
        free(list[i]);
    }
    free(list);
    if (!found)
        why = "Firmware files missing.\nCopy the 03.89 files to\ngames/6230i/firmware";
    else if (!why)
        why = make(dir, &p);
    if (!why)
        puts("firmware: nor.bin, pack.bin and content.bin made");
    free(p.nor);
    free(p.volume);
    free(p.content);
    return why;
}
