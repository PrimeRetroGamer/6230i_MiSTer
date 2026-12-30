// SPDX-License-Identifier: GPL-3.0-or-later
// A Java program as the phone's own installer takes it: a content pack like Nokia's, with one folder, the program's
// .jad and its .jar. The .jad is the one beside the .jar, else it is made from the .jar's manifest. The phone judges
// both.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "../common/n6230i_platform.h"
#include "java.h"

#define TEXT_MAX    0x10000u            // a manifest or a .jad

// ---------------------------------------------------------------- inflate (RFC 1951)

struct bits {
    const uint8_t *in;
    size_t n, at;
    uint32_t hold;
    unsigned have;
    int bad;
};

static unsigned take(struct bits *b, unsigned n)
{
    while (b->have < n) {
        if (b->at == b->n) {
            b->bad = 1;
            return 0;
        }
        b->hold |= (uint32_t)b->in[b->at++] << b->have;
        b->have += 8;
    }
    unsigned v = b->hold & ((1u << n) - 1u);
    b->hold >>= n;
    b->have -= n;
    return v;
}

struct code { uint16_t count[16], symbol[288]; };

static void code_make(struct code *c, const uint8_t *len, unsigned n)
{
    uint16_t at[16];

    memset(c->count, 0, sizeof c->count);
    for (unsigned i = 0; i < n; i++)
        c->count[len[i]]++;
    c->count[0] = 0;
    at[1] = 0;
    for (unsigned i = 1; i < 15; i++)
        at[i + 1] = (uint16_t)(at[i] + c->count[i]);
    for (unsigned i = 0; i < n; i++)
        if (len[i])
            c->symbol[at[len[i]]++] = (uint16_t)i;
}

static unsigned code_read(struct bits *b, const struct code *c)
{
    int v = 0, first = 0, index = 0;

    for (unsigned len = 1; len < 16 && !b->bad; len++) {
        v |= (int)take(b, 1);
        if (v - c->count[len] < first)
            return c->symbol[index + (v - first)];
        index += c->count[len];
        first = (first + c->count[len]) << 1;
        v <<= 1;
    }
    b->bad = 1;
    return 0;
}

// a block's own codes: 0, or -1
static int codes_read(struct bits *b, struct code *lit, struct code *dist)
{
    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    uint8_t len[320];
    unsigned nl = take(b, 5) + 257, nd = take(b, 5) + 1, nc = take(b, 4) + 4, i = 0;

    if (nl > 286 || nd > 30)
        return -1;
    memset(len, 0, 19);
    for (unsigned k = 0; k < nc; k++)
        len[order[k]] = (uint8_t)take(b, 3);
    code_make(lit, len, 19);
    while (i < nl + nd) {
        unsigned s = code_read(b, lit), v = 0, times = 1;

        if (b->bad || (s == 16 && !i))
            return -1;
        if (s < 16)
            v = s;
        else if (s == 16)
            v = len[i - 1];
        if (s >= 16)
            times = s == 16 ? 3 + take(b, 2) : s == 17 ? 3 + take(b, 3) : 11 + take(b, 7);
        if (i + times > nl + nd)
            return -1;
        while (times--)
            len[i++] = (uint8_t)v;
    }
    code_make(lit, len, nl);
    code_make(dist, len + nl, nd);
    return 0;
}

static void codes_fixed(struct code *lit, struct code *dist)
{
    uint8_t len[288];

    for (unsigned i = 0; i < 288; i++)
        len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
    code_make(lit, len, 288);
    memset(len, 5, 30);
    code_make(dist, len, 30);
}

// a block's contents from *at on: 0, or -1
static int block_read(struct bits *b, const struct code *lit, const struct code *dist, uint8_t *out, size_t *at,
                      size_t max)
{
    static const uint16_t len_base[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115,
        131, 163, 195, 227, 258 };
    static const uint8_t len_more[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const uint16_t dist_base[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537,
        2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
    size_t o = *at;

    for (;;) {
        unsigned s = code_read(b, lit);

        if (b->bad)
            return -1;
        if (s == 256)
            break;
        if (s < 256) {
            if (o == max)
                return -1;
            out[o++] = (uint8_t)s;
            continue;
        }
        s -= 257;
        if (s >= 29)
            return -1;
        size_t count = len_base[s] + take(b, len_more[s]);
        unsigned d = code_read(b, dist);

        if (b->bad || d >= 30)
            return -1;
        size_t back = dist_base[d] + take(b, d < 4 ? 0 : d / 2 - 1);

        if (b->bad || back > o || count > max - o)
            return -1;
        for (; count; count--, o++)
            out[o] = out[o - back];
    }
    *at = o;
    return 0;
}

// the length of what came out, or -1
static long inflate_raw(const uint8_t *in, size_t n, uint8_t *out, size_t max)
{
    enum { STORED, FIXED, DYNAMIC };
    struct bits b = { .in = in, .n = n };
    struct code lit, dist;
    size_t o = 0;
    unsigned last;

    do {
        last = take(&b, 1);
        unsigned type = take(&b, 2);

        if (type == STORED) {
            b.hold = b.have = 0;
            unsigned size = take(&b, 16);

            take(&b, 16);
            if (b.bad || size > b.n - b.at || size > max - o)
                return -1;
            memcpy(out + o, b.in + b.at, size);
            b.at += size;
            o += size;
            continue;
        }
        if (type == FIXED)
            codes_fixed(&lit, &dist);
        else if (type != DYNAMIC || codes_read(&b, &lit, &dist))
            return -1;
        if (block_read(&b, &lit, &dist, out, &o, max))
            return -1;
    } while (!last && !b.bad);
    return b.bad ? -1 : (long)o;
}

// ---------------------------------------------------------------- the .jar

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }

// META-INF/MANIFEST.MF into out (TEXT_MAX), ended by a 0
static int manifest(const uint8_t *z, size_t n, char *out)
{
    static const char want[] = "META-INF/MANIFEST.MF";
    size_t end, at;

    if (n < 22)
        return -1;
    for (end = n - 22; le32(z + end) != 0x06054B50u; end--)
        if (!end || n - end > 0x10000u + 22u)
            return -1;
    at = le32(z + end + 16);
    for (uint32_t k = le16(z + end + 10); k; k--) {
        if (at > n || n - at < 46 || le32(z + at) != 0x02014B50u)
            return -1;
        uint32_t method = le16(z + at + 10), packed = le32(z + at + 20), name = le16(z + at + 28),
                 from = le32(z + at + 42);

        if (n - at - 46 < name)
            return -1;
        if (name == sizeof want - 1 && !strncasecmp((const char *)z + at + 46, want, name)) {
            if (from > n || n - from < 30 || le32(z + from) != 0x04034B50u)
                return -1;
            size_t data = (size_t)from + 30 + le16(z + from + 26) + le16(z + from + 28);
            long size;

            if (data > n || packed > n - data)
                return -1;
            if (method == 8) {
                size = inflate_raw(z + data, packed, (uint8_t *)out, TEXT_MAX - 1);
            } else if (method == 0 && packed < TEXT_MAX) {
                memcpy(out, z + data, packed);
                size = (long)packed;
            } else {
                size = -1;
            }
            if (size < 0)
                return -1;
            out[size] = 0;
            return 0;
        }
        at += 46 + name + le16(z + at + 30) + le16(z + at + 32);
    }
    return -1;
}

// ---------------------------------------------------------------- the .jad

static int is(const char *line, const char *key) { return !strncasecmp(line, key, strlen(key)); }

// The text of a .jad, or with from_manifest the program's own lines of a manifest: its lines without breaks, then the
// .jar's name and size as they are in the pack. NULL: the manifest names no program. *app: it calls itself an
// application, not a game
static char *jad_make(char *text, int from_manifest, const char *name, size_t jar_size, int *app)
{
    char *out = malloc(2u * strlen(text) + 256u), *o = out, *p = text, *w = text;       // each line may grow by one
    int titled = 0, runs = 0;

    if (!out)
        return NULL;
    if (!strncmp(p, "\xEF\xBB\xBF", 3))
        p += 3;
    for (; *p; p++) {                       // a line that starts with a space goes on the one before it
        if (*p == '\r') {
            if (p[1] == '\n')
                continue;
            *p = '\n';
        }
        if (*p == '\n' && p[1] == ' ')
            p++;
        else
            *w++ = *p;
    }
    *w = 0;
    *app = 0;
    for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
        if (from_manifest && !is(line, "MIDlet") && !is(line, "MicroEdition") && !is(line, "Nokia"))
            continue;
        if (is(line, "MIDlet-Jar-URL") || is(line, "MIDlet-Jar-Size"))
            continue;
        if (is(line, "MIDlet-Certificate") || is(line, "MIDlet-Jar-RSA"))
            continue;                       // the phone refuses a program signed by someone it doesn't know
        titled |= is(line, "MIDlet-Name");
        runs |= is(line, "MIDlet-1");
        if (is(line, "Nokia-MIDlet-Category")) {
            char *v = strchr(line, ':');

            *app = v && is(v + 1 + strspn(v + 1, " "), "application");
        }
        o += sprintf(o, "%s\r\n", line);
    }
    if (from_manifest && (!titled || !runs)) {
        free(out);
        return NULL;
    }
    sprintf(o, "MIDlet-Jar-Size: %lu\r\nMIDlet-Jar-URL: %s.jar\r\n", (unsigned long)jar_size, name);
    return out;
}

// ---------------------------------------------------------------- the pack

struct pack { uint8_t *p; size_t at; };

static void put32(struct pack *k, uint32_t v)
{
    for (int i = 0; i < 4; i++, v >>= 8)
        k->p[k->at++] = (uint8_t)v;
}

static void align(struct pack *k)
{
    while (k->at & 3u)
        k->p[k->at++] = 0;
}

static void wide(struct pack *k, const char *s)
{
    do {
        k->p[k->at++] = (uint8_t)*s;
        k->p[k->at++] = 0;
    } while (*s++);
    align(k);
}

static uint32_t wide_size(const char *s) { return (uint32_t)(strlen(s) + 2u) / 2u * 4u; }

// 16 bytes, then twelve words (their offsets count from the first), the folder, the name and the contents
static void record(struct pack *k, const char *folder, const char *name, const void *data, uint32_t n, uint32_t kind,
                   uint32_t flag)
{
    uint32_t d = wide_size(folder), m = wide_size(name), at = 0x30u + d + m;
    const uint32_t head[16] = { 1, 16u + ((at + n + 3u) & ~3u), 0, 0,
                                0x30u + d, m / 2u, at, n, 0x30u, d / 2u, 0xFFFFu, 0,
                                0x080707D5u, 0x00063A0Au, kind, flag };     // a date and a time as in Nokia's packs

    for (int i = 0; i < 16; i++)
        put32(k, head[i]);
    wide(k, folder);
    wide(k, name);
    memcpy(k->p + k->at, data, n);
    k->at += n;
    align(k);
}

static uint8_t *load(const char *path, size_t max, size_t *n)
{
    FILE *f = fopen(path, "rb");
    uint8_t *b = f ? malloc(max + 1) : NULL;

    *n = b ? fread(b, 1, max + 1, f) : 0;
    if (f)
        fclose(f);
    if (b && (!*n || *n > max)) {
        free(b);
        b = NULL;
    }
    return b;
}

// the same file with another ending; an ending in capitals is tried too
static uint8_t *load_beside(const char *path, const char *ext, size_t max, size_t *n)
{
    char p[1100];
    size_t stem = strlen(path) - 4;
    uint8_t *b;

    snprintf(p, sizeof p, "%.*s%s", (int)stem, path, ext);
    b = load(p, max, n);
    if (b)
        return b;
    for (char *c = p + stem; *c; c++)
        if (*c >= 'a' && *c <= 'z')
            *c = (char)(*c - 32);
    return load(p, max, n);
}

// a file's name without its ending, nor what follows in brackets, such as a version
static void title_make(const char *base, size_t n, char *out, size_t max)
{
    size_t cut = strcspn(base, "[(");

    if (cut && cut < n)
        n = cut;
    while (n > 1 && base[n - 1] == ' ')
        n--;
    int more = n > max - 1;

    if (more)
        for (n = max - 4; n > 1 && (base[n - 1] == ' ' || base[n - 1] == '-'); n--)
            ;
    for (size_t i = 0; i < n; i++)
        if (((uint8_t)base[i] & 0xC0u) != 0x80u)        // one '?' for a letter, however many bytes it has
            *out++ = base[i] >= ' ' && base[i] < 127 ? base[i] : '?';
    strcpy(out, more ? "..." : "");
}

// The folder on the phone. A name that loses more than signs gets a mark of the whole one: another file's could come
// out the same
static void name_make(const char *base, size_t n, char *out, size_t max)
{
    uint32_t mark = 2166136261u;            // FNV-1a
    size_t m = 0;
    int lost = 0;

    for (const char *c = base; c < base + n; c++) {
        if (m && (*c == '[' || *c == '('))
            break;                          // the version and the like, in many file names
        mark = (mark ^ (uint8_t)*c) * 16777619u;
        lost |= (uint8_t)*c >= 0x80 || m == max - 1;
        if (m == max - 1)
            continue;
        int ok = (*c >= '0' && *c <= '9') || ((*c | 32) >= 'a' && (*c | 32) <= 'z') || *c == '-';

        if (ok || (m && out[m - 1] != '_'))
            out[m++] = ok ? *c : '_';
    }
    while (m && out[m - 1] == '_')
        m--;
    out[m] = 0;
    if (!m) {
        strcpy(out, "app");
        m = 3;
    }
    if (!lost)
        return;
    if (m > max - 6)
        m = max - 6;
    snprintf(out + m, max - m, "-%04x", (mark ^ mark >> 16) & 0xFFFFu);
}

const char *java_pack(const char *path, struct java *j)
{
    const char *why = "Not a Java app.", *base = strrchr(path, '/');
    size_t len = strlen(path), jar_n, jad_n;
    uint8_t *jar, *jad;
    char *text = NULL, *desc = NULL, folder[80];
    int app = 0;

    memset(j, 0, sizeof *j);
    base = base ? base + 1 : path;
    if (len < 5 || len > 1000 || (strcasecmp(path + len - 4, ".jar") && strcasecmp(path + len - 4, ".jad")))
        return why;
    title_make(base, (size_t)(path + len - 4 - base), j->title, sizeof j->title);
    name_make(base, (size_t)(path + len - 4 - base), j->name, sizeof j->name);
    jar = load_beside(path, ".jar", PL_PACK_SIZE, &jar_n);
    if (!jar)
        return "No .jar file, or over 8 MB.";
    jad = load_beside(path, ".jad", TEXT_MAX - 1, &jad_n);
    if (jad) {
        jad[jad_n] = 0;
        desc = jad_make((char *)jad, 0, j->name, jar_n, &app);
    } else {
        text = malloc(TEXT_MAX);
        if (text && !manifest(jar, jar_n, text))
            desc = jad_make(text, 1, j->name, jar_n, &app);
    }
    if (!desc)
        goto out;
    why = "MiSTer is out of memory.";
    struct pack k = { .p = malloc(jar_n + strlen(desc) + 2048u) };

    if (!k.p)
        goto out;
    const char *top = app ? "/java/applications/" : "/java/games/";

    snprintf(folder, sizeof folder, "%s%s/", top, j->name);
    put32(&k, 0);                           // the checksum and the length, set below
    put32(&k, 0);
    memcpy(k.p + k.at, "NAMF00.01.00", 12);
    k.at += 12;
    char file[48];

    record(&k, top, j->name, "", 0, 2, 0);
    snprintf(file, sizeof file, "%s.jad", j->name);
    record(&k, folder, file, desc, (uint32_t)strlen(desc), 0x10005u, 0);
    snprintf(file, sizeof file, "%s.jar", j->name);
    record(&k, folder, file, jar, (uint32_t)jar_n, 0x100001u, 1);
    put32(&k, 0);
    put32(&k, 16);
    put32(&k, 0);
    put32(&k, 0);
    j->size = (uint32_t)k.at;
    j->pack = k.p;
    k.at = 4;
    put32(&k, j->size);
    uint32_t sum = 0;

    for (uint32_t i = 4; i < j->size; i += 4)
        sum += le32(j->pack + i);
    k.at = 0;
    put32(&k, sum);
    why = NULL;
out:
    free(jar);
    free(jad);
    free(text);
    free(desc);
    return why;
}
