// SPDX-License-Identifier: GPL-3.0-or-later
// Stand-in for the 6230i's two DSPs: no DSP code runs, this plays the DSPs' side of their mailboxes.
//
// A mailbox is two rings of 16-bit words in the DSP's shared RAM and four cursors. The descriptors are 03.89's, at
// 0x89C1F8 (C-DSP, device 0x7C, media 0x12) and 0x89C270 (A-DSP, device 0x78, media 0x20). A record is a PhoNet
// message:
//     media, receiver device, sender device, resource, length (2, big-endian), then `length` bytes:
//     receiver object, sender object, transaction, message id, payload
// padded to a whole word, each word's first byte in its high half. The MCU moves POST first and fills the record in
// after that. The cursors count words: POST (the MCU's head), TOOK (our tail in the MCU's ring), HEAD (ours), TAIL (the
// MCU's tail in ours).
//
// The C-DSP also sets the sleep clock's event (CTSI bank 2 bit 8) for each time the radio listens. Once the phone is
// up, half of its timers wait for that event, the one that feeds the power chip's watchdog among them.
//
// The start: the MCU zeroes the cursors and enables "there is mail". The first record from a device it does not know
// installs the route to it; about 5 s on, its supervisor resets the phone if either route is missing.
#include "dev.h"
#include "../common/n6230i_platform.h"
#include "../common/n6230i_dec.h"

// the resources: what a message is about
enum { ALIVE = 0xDA, CLIP_BLOCK = 0xE1, CLIP = 0xE7, SPEECH = 0xE8, CLOCK = 0xF2, SOUND = 0xF3,
       MUSIC = 0xFE };
#define LATENCY     (HZ / 1000u)        // an answer comes a millisecond after its request (not measured)
#define BLOCK_AGAIN (HZ / 50u)
#define POLL        (HZ / 1000u)        // how often the MCU's ring is looked at: posting to it reaches no register
#define PAGING      (HZ / 26000u * 12240u)  // 102 frames of 60/13 ms: how often an idle phone listens for a call
#define PARTIAL     (HZ / 10u)          // a record the MCU has not finished posting after this long is damaged
#define QUEUE       24u
#define REC_MIN     40u                 // a request is at least this long to its handler, zeros after its end
#define REC_MAX     640u                // a clip's blocks are the longest, 528 bytes

struct rec {
    uint64_t at;
    uint32_t n;
    uint8_t b[172];                     // the radio's levels are the longest
};

static const struct conf {
    char name;
    uint8_t device, media;
    uint32_t api, cursors;              // the shared RAM; the cursors' place in it, in words
    uint32_t in_size, out_size;         // the MCU's ring at 0, ours after it
    uint8_t mail[2], taken[2];          // CTSI bank and bit: "there is mail", "the DSP took mail"
} CONF[2] = {
    { 'C', 0x7C, 0x12, 0x0C200000u, 0x7F8, 0x2F8, 0x500, { 2, 10 }, { 2, 9 } },
    { 'A', 0x78, 0x20, 0x0C210000u, 0x3E8, 0x1F4, 0x1F4, { 3, 10 }, { 3, 12 } },
};

static struct dsp {
    int running, hello;
    uint8_t music[10];                  // the last block of music's
    uint8_t clip[10];                   // the request that started a clip's pictures
    uint8_t picture[14];                // the picture asked for
    uint8_t speech[10];                 // the last of a clip's sound
    int clip_on, clip_paused, block_asked, picture_asked;
    uint64_t block_at;                  // no block is asked for before this
    uint32_t speech_asked;              // messages of sound not yet answered
    struct rec q[QUEUE];                // still to post, oldest first
    uint32_t nq;
    uint64_t poll, paging, partial;  // when to look at the ring; the next event (C-DSP); when a cut record is given up
    uint32_t ripe;                      // POST as the last look found it: the records before it are at least a POLL old
} g_dsp[2];

static volatile uint16_t *api(const struct conf *c) { return (volatile uint16_t *)plat_ram(c->api, 0x1000); }

static void enqueue(struct dsp *d, uint64_t at, const uint8_t *b, uint32_t n)
{
    uint32_t i;

    if (d->nq == QUEUE) {
        mlog("DSP: too many answers waiting");
        return;
    }
    for (i = d->nq++; i && d->q[i - 1].at > at; i--)
        d->q[i] = d->q[i - 1];
    d->q[i].at = at;
    d->q[i].n = n;
    for (uint32_t k = 0; k < n; k++)
        d->q[i].b[k] = b[k];
}

// an answer to `r`: device and objects swapped, the transaction kept; the payload is zeros but for `value` at `at`
static void reply(struct dsp *d, const struct conf *c, const uint8_t *r, uint32_t msg, uint32_t n, uint32_t value,
                  uint32_t after)
{
    uint8_t b[24] = { c->media, r[2], c->device, r[3], 0, (uint8_t)(4 + n), r[7], r[6], r[8], (uint8_t)msg };

    if (value)
        for (uint32_t k = 0; k < 4; k++)        // big-endian, after one byte (calibration only)
            b[11 + k] = (uint8_t)(value >> 8 * (3 - k));
    enqueue(d, g_now + after, b, 10 + n);
}

// a message of the radio's (net.c, gprs.c)
void dsp_radio(uint32_t res, uint32_t to, uint32_t from, uint32_t msg, const uint8_t *b, uint32_t n)
{
    uint8_t m[sizeof ((struct rec *)0)->b] = { CONF[0].media, 0, CONF[0].device, (uint8_t)res, 0, (uint8_t)(4u + n),
                                               (uint8_t)to, (uint8_t)from, 0, (uint8_t)msg };

    for (uint32_t i = 0; i < n; i++)
        m[10 + i] = b[i];
    enqueue(&g_dsp[0], g_now, m, 10u + n);
}

// The music player. 00 opens it; 02 starts a stream, its format in the second word (music_open); 06 hands over a
// block of the file: address and length in 16-bit words, and in the transaction byte a number, with bit 5 on the last
// block; 08 stops, 0A closes. The answers are id + 1 and a 16-bit status, 0 for good. 08's also tells where it stopped:
// the words played of the blocks not yet reported, and the tenths of a second. 0C reports a block as played, with its
// tenths; the phone keeps two blocks waiting and counts its place in the file and the time from these.
static void music_open(const uint8_t *r)
{
    static const uint8_t CODEC[] = { N6230IDEC_AAC, N6230IDEC_MP3, N6230IDEC_NONE, N6230IDEC_M4A, N6230IDEC_PCM };
    static const uint16_t RATE[] = { 8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000 };
    uint32_t format = r[11], rate = r[13], codec = format < sizeof CODEC ? CODEC[format] : N6230IDEC_NONE;

    if (codec == N6230IDEC_NONE || rate >= sizeof RATE / sizeof RATE[0]) {
        mlog("music: format %u, rate %u: not known, playing silence", format, rate);
        codec = N6230IDEC_NONE;
        rate = 0;
    }
    music_start(codec, RATE[rate], r[15] ? 2 : 1);
}

static void music(struct dsp *d, const struct conf *c, const uint8_t *r)
{
    uint32_t ask = r[9], bytes, tenths;

    if (ask == 2)
        music_open(r);
    if (ask == 6) {
        memcpy(d->music, r, sizeof d->music);
        music_block(2u * ((uint32_t)r[10] << 24 | (uint32_t)r[11] << 16 | (uint32_t)r[12] << 8 | r[13]),
                    2u * ((uint32_t)r[14] << 8 | r[15]), r[8], r[8] >> 5 & 1);
    }
    if (ask == 8 || ask == 10)
        music_stop(&bytes, &tenths);
    if (ask == 8) {
        uint8_t b[24] = { c->media, r[2], c->device, r[3], 0, 10, r[7], r[6], r[8], 9, 0, 0,
                          (uint8_t)(bytes >> 9), (uint8_t)(bytes >> 1), (uint8_t)(tenths >> 8), (uint8_t)tenths };

        enqueue(d, g_now + LATENCY, b, 16);
    } else
        reply(d, c, r, ask + 1, 2, 0, LATENCY);
}

static void music_report(struct dsp *d, const struct conf *c)
{
    uint32_t tag, tenths;

    while (music_used(&tag, &tenths)) {
        uint8_t b[24] = { c->media, d->music[2], c->device, MUSIC, 0, 6, d->music[7], d->music[6], (uint8_t)tag, 12,
                          (uint8_t)(tenths >> 8), (uint8_t)tenths };

        enqueue(d, g_now, b, 12);
    }
}

// The pictures of a clip (E7). 13 opens, 23 sets the contrast, 15 gives the format (0 and 1 H.263, 2 MPEG-4) and the
// size to make the pictures, 17 starts, 28 asks for the next one and 25 for one while paused, 19 pauses, 1B goes on, 1D
// stops, 1F closes. The DSP fetches the clip itself: it asks the phone for a block (E1/10) and gets it (E1/11) when
// there is one:
//     transaction, 11, FF08, status, packets, 1 when the last packet ends a picture, -, then the packets:
//     picture number (4), length (2), -, -, bytes, padded to 4. The clip's end is a packet with only an end code.
// The answer to a picture carries its number: the phone shows it when the clip's clock gets there.
static void clip(struct dsp *d, const struct conf *c, const uint8_t *r)
{
    uint32_t ask = r[9];

    if (ask == 0x25 || ask == 0x28) {
        memcpy(d->picture, r, sizeof d->picture);
        d->picture_asked = 1;
        return;
    }
    if (ask == 0x23)
        video_contrast(r[11]);
    if (ask == 0x15)
        video_start(r[11] == 2 ? N6230IVID_MPEG4 : N6230IVID_H263, (uint32_t)r[14] << 8 | r[15],
                    (uint32_t)r[16] << 8 | r[17]);
    if (ask == 0x17) {
        memcpy(d->clip, r, sizeof d->clip);
        d->clip_on = 1;
        d->clip_paused = d->block_asked = 0;
        d->block_at = 0;
    }
    if (ask == 0x19 || ask == 0x1B)
        d->clip_paused = ask == 0x19;
    if (ask == 0x13 || ask == 0x1D || ask == 0x1F) {
        video_stop();
        d->clip_on = d->picture_asked = 0;
    }
    reply(d, c, r, ask + 1, 2, 0, LATENCY);
}

static void clip_block(struct dsp *d, const uint8_t *r, uint32_t n)
{
    d->block_asked = 0;
    if (!r[12] && n >= 8u + N6230IVID_BLOCK)
        video_block(r + 8);
    else
        d->block_at = g_now + BLOCK_AGAIN;      // none now: the phone has not yet seen that the clip goes on
}

// The sound of a clip (E8): AMR in frames of 20 ms. 20 opens, 26 brings frames, 23 plays, 28 pauses, 2A closes. 27, the
// answer to 26, asks for more.
static void speech(struct dsp *d, const struct conf *c, const uint8_t *r, uint32_t n)
{
    uint32_t ask = r[9], left, unused;

    if (ask == 0x26) {                  // status, count, then 36 bytes for each: -, the type byte, the frame
        left = r[13];
        for (uint32_t at = 14; left && at + 36u <= n; at += 36u, left--)
            speech_frame(r + at + 1);
        memcpy(d->speech, r, sizeof d->speech);
        d->speech_asked++;
        return;
    }
    if (ask == 0x20) {
        speech_start();
        d->speech_asked = 0;
    }
    if (ask == 0x23 || ask == 0x28)
        speech_play(ask == 0x23);
    if (ask == 0x2A) {
        music_stop(&unused, &unused);
        d->speech_asked = 0;
    }
    reply(d, c, r, ask + 1, 2, 0, LATENCY);
}

static void clip_run(struct dsp *d, const struct conf *c)
{
    const uint8_t *r = d->picture;
    struct picture p = { 0, 0, 0, 0 };
    uint32_t at;
    int got;

    if (d->speech_asked && speech_room()) {
        d->speech_asked--;
        reply(d, c, d->speech, 0x27, 2, 0, 0);
    }
    if (d->clip_on && !d->clip_paused && !d->block_asked && g_now >= d->block_at && video_room()) {
        const uint8_t b[12] = { c->media, d->clip[2], c->device, CLIP_BLOCK, 0, 6,
                                d->clip[7], d->clip[6], 0, 0x10, 0xFF, 8 };

        d->block_asked = 1;
        enqueue(d, g_now, b, sizeof b);
    }
    if (!d->picture_asked)
        return;
    if (d->clip_paused)
        video_paused();
    at = (uint32_t)r[10] << 24 | (uint32_t)r[11] << 16 | (uint32_t)r[12] << 8 | r[13];
    got = video_picture(at ? PL_SDRAM_GPA + 2u * at : 0, &p);        // in 16-bit words. 0: not to be shown
    if (!got)
        return;
    d->picture_asked = 0;
    if (got < 0 && d->clip_on) {
        d->clip_on = 0;                 // the decoder is gone: the clip runs on without pictures
        mlog("video: no picture");
    }
    if (r[9] == 0x28) {
        uint8_t b[26] = { c->media, r[2], c->device, r[3], 0, 20, r[7], r[6], r[8], 0x29, 0, got < 0, 0,
                          (uint8_t)p.last, (uint8_t)(p.number >> 24), (uint8_t)(p.number >> 16),
                          (uint8_t)(p.number >> 8), (uint8_t)p.number,
                          0, 0, 0, 0, 0, (uint8_t)p.w, 0, (uint8_t)p.h };

        enqueue(d, g_now, b, sizeof b);
    } else {
        uint8_t b[24] = { c->media, r[2], c->device, r[3], 0, 18, r[7], r[6], r[8], 0x26,
                          (uint8_t)(p.number >> 24), (uint8_t)(p.number >> 16), (uint8_t)(p.number >> 8),
                          (uint8_t)p.number,
                          0, 0, 0, 0, 0, got < 0, 0, (uint8_t)p.w, 0, (uint8_t)p.h };

        enqueue(d, g_now, b, sizeof b);
    }
}

static void handle(struct dsp *d, const struct conf *c, const uint8_t *r, uint32_t n)
{
    static uint32_t told[2];
    uint32_t res = r[3], msg = n > 9 ? r[9] : 0x100u;

    if (c == CONF && net_request(r, n))
        return;
    if (res == MUSIC && msg <= 10 && !(msg & 1))
        music(d, c, r);
    else if (res == CLIP && msg >= 0x13 && msg <= 0x28)
        clip(d, c, r);
    else if (res == CLIP_BLOCK && msg == 0x11)
        clip_block(d, r, n);
    else if (res == SPEECH && msg >= 0x20 && msg <= 0x2A)
        speech(d, c, r, n);
    else if (res == ALIVE && msg == 0)
        reply(d, c, r, 1, 0, 0, LATENCY);
    else if (res == CLOCK && msg == 3)   // 13 MHz counted over 2^16 periods of the sleep clock: two seconds, both exact
        reply(d, c, r, 4, 5, 2u * 13000000u, 2u * HZ);
    else if (res == SOUND && msg == 1)   // the sound server's set-up
        reply(d, c, r, 2, 0, 0, LATENCY);
    else if (res == SOUND && msg == 0x13)
        music_volume(r[11]);
    else if (res == SOUND && msg == 0)
        tone_ask(r, n);
    else if (told[c - CONF]++ < 20u)
        mlog("%c-DSP: not answered %02x/%02x, %u bytes", (uint32_t)c->name, res, msg, n);
}

static void receive(struct dsp *d, const struct conf *c)
{
    volatile uint16_t *m = api(c), *cur = m + c->cursors;
    uint32_t now = cur[0], post = d->ripe, took = cur[1], left, words, len, i;
    static uint8_t r[REC_MAX];

    d->ripe = now;
    if (now >= c->in_size || took >= c->in_size || post == took)
        return;
    while (took != post) {
        left = (post + c->in_size - took) % c->in_size;
        len = left >= 3 ? m[(took + 2) % c->in_size] & 0x7FFFu : 0;
        words = (len + 7u) >> 1;
        if (!len || words > left) {
            if (!d->partial)
                d->partial = g_now + PARTIAL;
            if (g_now < d->partial)
                break;                  // the MCU is still writing it
            mlog("%c-DSP: bad record at %x of %x", (uint32_t)c->name, took, post);
            d->partial = 0;
            took = post;
            break;
        }
        for (i = 0; i < sizeof r && (i < REC_MIN || i < len + 6u); i++)
            r[i] = i < len + 6u ? (uint8_t)(m[(took + i / 2) % c->in_size] >> (i & 1 ? 0 : 8)) : 0;
        d->partial = 0;
        handle(d, c, r, len + 6u < sizeof r ? len + 6u : sizeof r);
        for (; words; words--, took = (took + 1u) % c->in_size)
            m[took] = 0;                // what is not written yet then has no length
    }
    if (took == cur[1])
        return;
    cur[1] = (uint16_t)took;
    ctsi_raise(c->taken[0], c->taken[1]);
}

static int post(const struct conf *c, const struct rec *r)      // 0: it does not fit yet
{
    volatile uint16_t *m = api(c), *cur = m + c->cursors, *ring = m + c->in_size;
    uint32_t head = cur[2], tail = cur[3], n = (r->n + 1u) / 2u;

    if (head >= c->out_size || tail >= c->out_size || (tail + c->out_size - head - 1u) % c->out_size < n)
        return 0;
    for (uint32_t i = 0; i < n; i++)
        ring[(head + i) % c->out_size] = (uint16_t)(r->b[2 * i] << 8 | (2 * i + 1 < r->n ? r->b[2 * i + 1] : 0));
    cur[2] = (uint16_t)((head + n) % c->out_size);
    ctsi_raise(c->mail[0], c->mail[1]);
    return 1;
}

void dsp_run(void)
{
    snd_run();
    music_report(&g_dsp[1], &CONF[1]);
    clip_run(&g_dsp[1], &CONF[1]);
    for (unsigned k = 0; k < 2; k++) {
        struct dsp *d = &g_dsp[k];
        const struct conf *c = &CONF[k];

        if (!d->running)
            continue;
        if (k == 0 && g_now >= d->paging) {
            d->paging = g_now + PAGING;
            ctsi_raise(2, 8);
        }
        if (!d->hello) {
            const uint8_t b[8] = { c->media, 0, c->device, ALIVE, 0, 2, 0, 0 };

            if (ctsi_masked(c->mail[0], c->mail[1])) {
                d->poll = g_now + POLL;
                continue;               // the MCU's reader is not ready yet
            }
            d->hello = 1;
            enqueue(d, g_now, b, sizeof b);
        }
        if (g_now >= d->poll) {         // not on every trap: the MCU may be in the middle of a record
            d->poll = g_now + POLL;
            receive(d, c);
            if (k == 0)
                net_run();
        }
        while (d->nq && d->q[0].at <= g_now && post(c, &d->q[0])) {
            d->nq--;
            for (uint32_t i = 0; i < d->nq; i++)
                d->q[i] = d->q[i + 1];
        }
    }
}

uint64_t dsp_next(void)
{
    uint64_t t = snd_next();

    for (unsigned k = 0; k < 2; k++) {
        const struct dsp *d = &g_dsp[k];

        if (!d->running)
            continue;
        if (d->poll < t)
            t = d->poll;
        if (d->nq && d->q[0].at > g_now && d->q[0].at < t)
            t = d->q[0].at;
    }
    return t;
}

void dsp_hold(unsigned k, int held)
{
    struct dsp *d = &g_dsp[k];

    d->running = !held;
    d->hello = 0;
    d->nq = 0;
    d->poll = g_now;
    d->paging = g_now + PAGING;
    d->partial = 0;
    d->clip_on = d->picture_asked = 0;
    d->speech_asked = 0;
    if (k == 0)
        net_reset();
    if (k == 1) {
        snd_reset();
        video_stop();
    }
    d->ripe = 0;                        // the MCU zeroes the cursors before it lets the DSP go
    mlog("%c-DSP %s", (uint32_t)CONF[k].name, held ? "held" : "released");
}

void dsp_init(void)
{
    memset(g_dsp, 0, sizeof g_dsp);
}
