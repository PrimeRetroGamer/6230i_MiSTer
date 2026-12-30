// SPDX-License-Identifier: GPL-3.0-or-later
// The core's registers, memory reads and screenshots, for diagnostics.
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "ctl.h"

int cmd_fpga(void)
{
    uint32_t keys = mrd(PL_CORE_KEYS);

    printf("core: magic %08x, beat %u; keys %06x, CPU speed %u in the OSD\n", mrd(PL_CORE_MAGIC), mrd(PL_CORE_BEAT),
           keys & ((1u << N6230IK_COUNT) - 1u), keys >> PL_KEYS_SPEED & 7u);
    printf("screen: %u pictures read, %08x shown; OSD requests %02x\n", mrd(PL_CORE_OSD) >> 8, mrd(PL_CORE_PUB),
           mrd(PL_CORE_OSD) & 0xFFu);
    return 0;
}

int cmd_peek(uint32_t pa, uint32_t n)
{
    uint32_t i;
    pa &= ~3u;
    for (i = 0; i < n; i++) {
        if (i % 4 == 0)
            printf("%s%08x:", i ? "\n" : "", pa + i * 4);
        printf(" %08x", mrd(pa + i * 4));
    }
    printf("\n");
    return 0;
}

int cmd_dump(uint32_t pa, uint32_t len, const char *path)
{
    FILE *f = fopen(path, "wb");
    static uint32_t buf[1 << 14];
    uint32_t off, n;

    if (!f) {
        printf("%s: %s\n", path, strerror(errno));
        return 1;
    }
    for (off = 0; off < len; off += n) {
        n = len - off < sizeof buf ? len - off : sizeof buf;
        for (uint32_t i = 0; i < n; i += 4)
            buf[i / 4] = mrd(pa + off + i);
        if (fwrite(buf, 1, n, f) != n) {
            perror(path);
            fclose(f);
            return 1;
        }
    }
    int failed = fflush(f);
    if (!failed)
        failed = fsync(fileno(f));
    if (fclose(f))
        failed = -1;
    if (failed) {
        perror(path);
        return 1;
    }
    printf("wrote %u bytes to %s\n", len, path);
    return 0;
}

static uint32_t crc32b(uint32_t c, const uint8_t *p, uint32_t n)
{
    uint32_t k;

    c = ~c;
    while (n--) {
        c ^= *p++;
        for (k = 0; k < 8; k++)
            c = c >> 1 ^ (0xEDB88320u & -(c & 1u));
    }
    return ~c;
}

static void png_chunk(FILE *f, const char *type, const uint8_t *d, uint32_t n)
{
    uint8_t h[8] = { (uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n };
    uint32_t c;

    memcpy(h + 4, type, 4);
    c = crc32b(crc32b(0, h + 4, 4), d, n);
    fwrite(h, 1, 8, f);
    if (n)
        fwrite(d, 1, n, f);
    h[0] = (uint8_t)(c >> 24);
    h[1] = (uint8_t)(c >> 16);
    h[2] = (uint8_t)(c >> 8);
    h[3] = (uint8_t)c;
    fwrite(h, 1, 4, f);
}

// The picture the core shows, as 0x00RRGGBB. 0: there is one
static int picture(uint32_t *px, uint32_t *w, uint32_t *h)
{
    for (unsigned attempt = 0; attempt < 3; attempt++) {
        uint32_t pub = mrd(PL_CORE_PUB);

        if (!(pub & PL_PUB_VALID))
            return -1;
        for (uint32_t i = 0; i < *w * *h; i++) {
            uint32_t two = mrd(PL_PRESENT_BASE + (pub & 3u) * PL_PRESENT_STRIDE + (i & ~1u) * 2);
            uint32_t p = i & 1u ? two >> 16 : two & 0xFFFFu;

            px[i] = (p >> 11) * 255u / 31u << 16 | (p >> 5 & 63u) * 255u / 63u << 8 | (p & 31u) * 255u / 31u;
        }
        if (pub == mrd(PL_CORE_PUB))        // else overwritten meanwhile, perhaps
            return 0;
    }
    return -1;
}

// The picture the core shows as an RGB PNG (stored deflate blocks), scaled by 1..4
int cmd_shot(const char *path, unsigned scale)
{
    static uint32_t px[PL_FB_W * PL_FB_H];
    static uint8_t raw[(PL_FB_W * 3 * 4 + 1) * PL_FB_H * 4];
    static uint8_t z[sizeof raw + (sizeof raw / 65535 + 1) * 5 + 16];
    uint32_t w = PL_FB_W, h = PL_FB_H, n = 0, zn = 0, a = 1, b = 0;

    if (scale < 1 || scale > 4) {
        puts("scale 1..4");
        return 1;
    }
    if (picture(px, &w, &h)) {
        puts("no picture shown yet");
        return 1;
    }
    for (uint32_t y = 0; y < h * scale; y++) {
        raw[n++] = 0;
        for (uint32_t x = 0; x < w * scale; x++) {
            uint32_t v = px[y / scale * w + x / scale];
            raw[n++] = (uint8_t)(v >> 16);
            raw[n++] = (uint8_t)(v >> 8);
            raw[n++] = (uint8_t)v;
        }
    }
    w *= scale;
    h *= scale;
    z[zn++] = 0x78;
    z[zn++] = 0x01;
    for (uint32_t i = 0; i < n; i += 65535) {
        uint32_t m = n - i < 65535 ? n - i : 65535;
        z[zn++] = i + m >= n;
        z[zn++] = (uint8_t)m;
        z[zn++] = (uint8_t)(m >> 8);
        z[zn++] = (uint8_t)~m;
        z[zn++] = (uint8_t)(~m >> 8);
        memcpy(z + zn, raw + i, m);
        zn += m;
    }
    for (uint32_t i = 0; i < n; i++) {
        a = (a + raw[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    z[zn++] = (uint8_t)(b >> 8);
    z[zn++] = (uint8_t)b;
    z[zn++] = (uint8_t)(a >> 8);
    z[zn++] = (uint8_t)a;
    const uint8_t ihdr[13] = { 0, 0, (uint8_t)(w >> 8), (uint8_t)w, 0, 0, (uint8_t)(h >> 8), (uint8_t)h, 8, 2 };
    FILE *f = fopen(path, "wb");
    if (!f) {
        printf("%s: %s\n", path, strerror(errno));
        return 1;
    }
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    png_chunk(f, "IHDR", ihdr, 13);
    png_chunk(f, "IDAT", z, zn);
    png_chunk(f, "IEND", NULL, 0);
    int failed = ferror(f);
    if (fclose(f) || failed) {
        printf("%s: write failed\n", path);
        return 1;
    }
    printf("wrote %s (%ux%u)\n", path, w, h);
    return 0;
}
