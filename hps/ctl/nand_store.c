// SPDX-License-Identifier: GPL-3.0-or-later
// The OneNAND's image, saved a few blocks at a time through a redo log. NAME.wal, once it is on the card, is one save;
// NAME.tmp is never replayed.
// Only this controller writes the image. Keep the image and any pending log together.
// Names are made durable with syncfs: the exFAT driver of MiSTer's kernel leaves folder entries and the allocation
// map in memory at fsync, for up to half a minute, while file data goes to the card at once. The image would change
// before its log is on the card, and a log's old name could outlive its content.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "ctl.h"
#include "nand_store.h"

// Little endian. The checksum after the records covers the header, the ascending block numbers and the bytes
struct header { uint32_t magic, count, blocks, bytes; };
struct record { uint32_t block; uint8_t data[PL_NAND_BLOCK]; };
#define WAL_MAGIC   0x314C574Eu         // NWL1

struct store {
    const char *path;
    char wal[64], tmp[64];
    int folder;                         // open, for syncfs
};

static uint32_t checksum(const void *buf, size_t len)
{
    uint32_t table[256], crc = ~0u;
    const uint8_t *p = buf;

    for (uint32_t i = 0; i < 256; i++) {
        uint32_t x = i;

        for (int j = 0; j < 8; j++)
            x = x >> 1 ^ (x & 1u ? 0xEDB88320u : 0u);
        table[i] = x;
    }
    while (len--)
        crc = table[(crc ^ *p++) & 255u] ^ crc >> 8;
    return ~crc;
}

static int transfer(int fd, void *buf, size_t len, off_t at, int writing)
{
    uint8_t *p = buf;

    while (len) {
        ssize_t n = writing ? pwrite(fd, p, len, at) : pread(fd, p, len, at);

        if (n < 0 && errno == EINTR)
            continue;
        if (!n)
            errno = EIO;
        if (n <= 0)
            return -1;
        p += n;
        at += n;
        len -= (size_t)n;
    }
    return 0;
}

static int finish(int fd, int failed)   // closes a written file; failed or not, errno is the first failure's
{
    int e;

    if (!failed)
        failed = fsync(fd);
    e = errno;
    if (close(fd) && !failed)
        return -1;
    errno = e;
    return failed;
}

static int damaged(void)
{
    errno = EBADMSG;
    return -1;
}

static int store_open(struct store *s, const char *path)
{
    const char *slash = strrchr(path, '/');

    s->path = path;
    snprintf(s->wal, sizeof s->wal, "%s.wal", path);
    snprintf(s->tmp, sizeof s->tmp, "%s.tmp", path);        // names over 15 characters are at risk: replace.c
    char folder[64];
    snprintf(folder, sizeof folder, "%.*s", slash ? (int)(slash - path) : 1, slash ? path : ".");
    s->folder = open(folder, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    return s->folder < 0 ? -1 : 0;
}

static int apply(const struct store *s, struct record *r, uint32_t n)       // the log is on the card
{
    int fd = open(s->path, O_WRONLY | O_CLOEXEC), failed = 0;

    if (fd < 0)
        return -1;
    for (uint32_t i = 0; i < n && !failed; i++)
        failed = transfer(fd, r[i].data, PL_NAND_BLOCK, (off_t)r[i].block * PL_NAND_BLOCK, 1);
    if (finish(fd, failed) || unlink(s->wal))
        return -1;
    return syncfs(s->folder);
}

// the whole log is looked at before the first block changes
static int replay(const struct store *s, int fd, off_t size, int image)
{
    struct header *h;
    struct record *r;
    size_t len = (size_t)size - sizeof(uint32_t);
    uint32_t stored;
    int result = -1;

    if (size < (off_t)(sizeof *h + sizeof stored) || size > (off_t)(PL_NAND_SIZE + PL_NAND_SIZE / 8u))
        return damaged();
    h = malloc(len);
    if (!h || transfer(fd, h, len, 0, 0) || transfer(fd, &stored, sizeof stored, (off_t)len, 0))
        goto done;
    r = (struct record *)(h + 1);
    if (!image || h->magic != WAL_MAGIC || h->bytes != PL_NAND_BLOCK || h->blocks != PL_NAND_BLOCKS || !h->count ||
        h->count > PL_NAND_BLOCKS || len != sizeof *h + h->count * sizeof *r || checksum(h, len) != stored) {
        damaged();
        goto done;
    }
    for (uint32_t i = 0; i < h->count; i++)
        if (r[i].block >= PL_NAND_BLOCKS || (i && r[i].block <= r[i - 1].block)) {
            damaged();
            goto done;
        }
    // an earlier attempt may have failed right after the log got its name
    if (syncfs(s->folder) || apply(s, r, h->count))
        goto done;
    say("%s: %u blocks from an interrupted save", s->path, h->count);
    result = NAND_READY;
done:
    free(h);
    return result;
}

static int recover(const struct store *s)
{
    struct stat st;
    int image = !lstat(s->path, &st), fd, result;

    if (!image && errno != ENOENT)
        return -1;
    if (image && !S_ISREG(st.st_mode)) {
        errno = EISDIR;
        return -1;
    }
    if (image && st.st_size != (off_t)PL_NAND_SIZE)
        return damaged();
    fd = open(s->wal, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return errno != ENOENT ? -1 : image ? NAND_READY : NAND_NONE;
    result = fstat(fd, &st) ? -1 : replay(s, fd, st.st_size, image);
    int e = errno;
    close(fd);
    errno = e;
    return result;
}

// After recover found damage: the image without its damaged log, or no image at all
static int rescue(const struct store *s)
{
    struct stat st;
    int image = !lstat(s->path, &st) && st.st_size == (off_t)PL_NAND_SIZE;

    if ((!access(s->wal, F_OK) && set_aside(s->wal)) || (!image && !access(s->path, F_OK) && set_aside(s->path)))
        return -1;
    return image ? NAND_OLDER : NAND_LOST;
}

int nand_recover(const char *path)
{
    struct store s;
    int r;

    if (store_open(&s, path))
        return errno == ENOENT ? NAND_NONE : -1;
    r = recover(&s);
    if (r < 0 && errno == EBADMSG)
        r = rescue(&s);
    close(s.folder);
    return r;
}

// a new image, or the log of the changed blocks: under its name only once it is on the card
static int write_out(const struct store *s, struct header *h, int image)
{
    struct record *r = (struct record *)(h + 1);
    size_t len = sizeof *h + h->count * sizeof *r;
    int fd = open(s->tmp, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0644), failed = 0;

    if (fd < 0)
        return -1;
    if (image) {
        uint32_t crc = checksum(h, len);

        failed = transfer(fd, h, len, 0, 1) || transfer(fd, &crc, sizeof crc, (off_t)len, 1);
    }
    for (uint32_t i = 0; !image && i < h->count && !failed; i++)
        failed = transfer(fd, r[i].data, PL_NAND_BLOCK, (off_t)i * PL_NAND_BLOCK, 1);
    if (finish(fd, failed) || syncfs(s->folder) || rename(s->tmp, image ? s->wal : s->path)) {
        int e = errno;

        unlink(s->tmp);                 // a full card: leave the room to other files
        errno = e;
        return -1;
    }
    return syncfs(s->folder) || (image && apply(s, r, h->count)) ? -1 : 0;
}

int nand_commit(const char *path, volatile uint8_t *dirty, void (*read_block)(unsigned, void *), int (*settled)(void))
{
    uint8_t todo[PL_NAND_BLOCKS] = { 0 };
    struct store s;
    struct header *h = NULL;
    struct record *r;
    uint32_t n = 0;
    int image, rc = -1, e;

    if (store_open(&s, path))
        return -1;
    image = recover(&s);                // an earlier save's log may still be there
    if (image < 0 && errno == EBADMSG)
        image = rescue(&s);
    if (image < 0)
        goto done;
    image = image == NAND_READY || image == NAND_OLDER;
    for (unsigned b = 0; b < PL_NAND_BLOCKS; b++) {
        if (image && !dirty[b])
            continue;                   // not cleared: the phone may mark it at this moment
        todo[b] = 1;
        n++;
        dirty[b] = 0;                   // before its data is read: a later write marks it again
    }
    __sync_synchronize();
    rc = 0;
    if (!n)
        goto done;
    rc = -1;
    h = malloc(sizeof *h + n * sizeof *r);
    if (!h)
        goto done;
    *h = (struct header){ WAL_MAGIC, n, PL_NAND_BLOCKS, PL_NAND_BLOCK };
    r = (struct record *)(h + 1);
    for (unsigned b = 0; b < PL_NAND_BLOCKS; b++)
        if (todo[b]) {
            r->block = b;
            read_block(b, r->data);
            r++;
        }
    if (!settled())
        errno = EAGAIN;
    else if (!write_out(&s, h, image))
        rc = (int)n;
done:
    e = errno;
    free(h);
    for (unsigned b = 0; rc < 0 && b < PL_NAND_BLOCKS; b++)
        if (todo[b])
            dirty[b] = 1;
    close(s.folder);
    errno = e;
    return rc;
}
