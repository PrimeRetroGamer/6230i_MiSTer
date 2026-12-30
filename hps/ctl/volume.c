// SPDX-License-Identifier: GPL-3.0-or-later
// Reads the small FAT12 volume that a language or content pack is: folder PPM_0, in it a folder for each chunk, named
// NUMBER_TAG, with the chunk's head and records as files, in their order.
#include <stdlib.h>
#include <string.h>
#include "volume.h"

#define ENTRY       32u
#define NAME_MAX_   64u
enum { ATTR = 11, ATTR_LONG = 0x0F, ATTR_VOLUME = 8, ATTR_FOLDER = 0x10, FIRST = 26, SIZE = 28, DELETED = 0xE5 };

struct volume {
    const uint8_t *v;
    uint32_t size, fat, clusters, root, root_size, data, cluster;       // in bytes, but for clusters
};
struct entry { char name[NAME_MAX_]; uint32_t first, size; int folder; };

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }

static int volume_open(struct volume *o, const uint8_t *v, uint32_t size)
{
    uint64_t data;

    if (size < 512 || le16(v + 11) != 512 || !v[13] || !v[16])
        return -1;
    o->v = v;
    o->size = size;
    o->cluster = 512u * v[13];
    o->fat = 512u * le16(v + 14);
    o->root = o->fat + 512u * v[16] * le16(v + 22);
    o->root_size = ENTRY * le16(v + 17);
    data = (uint64_t)512u * v[16] * le16(v + 22) + o->fat + o->root_size;
    if (data >= size)
        return -1;
    o->data = (uint32_t)data;
    o->clusters = (size - o->data) / o->cluster;
    if (o->clusters > 512u * le16(v + 22) * 2u / 3u - 2u)
        o->clusters = 512u * le16(v + 22) * 2u / 3u - 2u;
    return 0;
}

static uint32_t next(const struct volume *o, uint32_t c)
{
    uint32_t two = le16(o->v + o->fat + c * 3u / 2u);   // an entry has 12 bits

    return c & 1u ? two >> 4 : two & 0xFFFu;
}

// a file's or a folder's bytes, n of them, or all there are if n is 0. NULL: damaged
static uint8_t *contents(const struct volume *o, uint32_t first, uint32_t *n)
{
    uint32_t room = *n ? *n : o->clusters * o->cluster, at = 0, left = o->clusters;
    uint8_t *d = malloc(room);

    for (uint32_t c = first; d && at < room && c < 0xFF8u; c = next(o, c)) {
        uint32_t part = room - at < o->cluster ? room - at : o->cluster;

        if (c < 2 || c - 2u >= o->clusters || !left--)
            break;
        memcpy(d + at, o->v + o->data + (c - 2u) * o->cluster, part);
        at += part;
    }
    if (*n && at != *n) {
        free(d);
        return NULL;
    }
    *n = at;
    return d;
}

// the entry at *at in a folder, with its long name; *at moves behind it. 0: there is no further one
static int entry(const uint8_t *d, uint32_t n, uint32_t *at, struct entry *e)
{
    static const uint8_t PLACE[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

    memset(e, 0, sizeof *e);
    for (; *at + ENTRY <= n && d[*at]; *at += ENTRY) {
        const uint8_t *p = d + *at;

        if (p[0] != DELETED && p[ATTR] == ATTR_LONG) {
            uint32_t k = 13u * ((p[0] & 0x1Fu) - 1u);

            for (uint32_t i = 0; i < 13 && k + i < NAME_MAX_ - 1u; i++)
                e->name[k + i] = (char)p[PLACE[i]];
            continue;
        }
        if (p[0] == DELETED || p[0] == '.' || p[ATTR] & ATTR_VOLUME) {
            memset(e, 0, sizeof *e);
            continue;
        }
        e->first = le16(p + FIRST);
        e->size = le32(p + SIZE);
        e->folder = (p[ATTR] & ATTR_FOLDER) != 0;
        *at += ENTRY;
        return 1;
    }
    return 0;
}

// the folder in d whose name ends so. NULL: there is none
static uint8_t *folder(const struct volume *o, const uint8_t *d, uint32_t n, const char *ending, uint32_t *size)
{
    struct entry e;

    for (uint32_t at = 0; entry(d, n, &at, &e);) {
        size_t have = strlen(e.name), want = strlen(ending);

        if (e.folder && have >= want && !strcmp(e.name + have - want, ending)) {
            *size = 0;
            return contents(o, e.first, size);
        }
    }
    return NULL;
}

uint8_t *volume_chunk(const uint8_t *v, uint32_t size, const char *tag, uint32_t *n)
{
    struct volume o;
    struct entry e;
    uint32_t main_n, sub_n, part;
    uint8_t *main_, *sub = NULL, *out = NULL;

    *n = 0;
    if (volume_open(&o, v, size))
        return NULL;
    main_ = folder(&o, v + o.root, o.root_size, "PPM_0", &main_n);
    if (main_)
        sub = folder(&o, main_, main_n, tag, &sub_n);
    if (sub)
        out = malloc(size);
    for (uint32_t at = 0; out && entry(sub, sub_n, &at, &e);) {
        uint8_t *d = NULL;

        part = e.size;
        if (!part || part > size - *n || !(d = contents(&o, e.first, &part))) {
            free(out);
            out = NULL;
            break;
        }
        memcpy(out + *n, d, part);
        *n += part;
        free(d);
    }
    free(main_);
    free(sub);
    return out;
}
