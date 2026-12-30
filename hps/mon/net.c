// SPDX-License-Identifier: GPL-3.0-or-later
// The mobile network: one GSM 900 cell of the test network 001/01, as the C-DSP's radio would hear it.
//
// The 6230i has no separate modem: the whole GSM stack runs in its firmware, down to 23-octet blocks and access bursts,
// which it exchanges with layer 1 in the C-DSP (resource 0xF0, from object 3). This file is that layer 1 and the
// network behind it:
//
//     the search      0x55 scan -> 0x8B levels, 0x56 list -> 0x80 with the cell's synchronisation or 0x8A for each
//                     other carrier
//     the camped cell 0x02 names the blocks to hear -> 0x80 with the broadcast and paging blocks, 0x83 with the level
//     a connection    0x0C access burst -> 0x84 with its frame; the assigned channel's blocks: 0x80 down, 0x86 asks for
//                     one, 0x1B up
//     packet data     the packet channel's blocks (gprs.c), those with data over resource 0xFD
//
// The network takes the phone's registration, tells it the carrier's name, and sends the Internet settings once. It
// refuses calls and messages.
//
// Layer 1's message layouts come from the ngfxe project's documentation (https://github.com/defteame/ngfxe); the code
// is our own. The rest is 3GPP: TS 45.002 (what is on the air when), 44.006 (the link), 44.018, 24.008, 24.011, 23.040.
#include "dev.h"
#include "cell.h"

#define FRAME       (HZ / 26000u * 120u)    // 60/13 ms
#define START_MOD   42432u                  // a starting time's cycle
#define START_AHEAD 32024u

#define LEVEL       62u                     // -dBm, until Linux says
#define SDCCH_TN    1u
#define GRANT_WAIT  8u                      // frames from an access burst to its answer
#define PAGE_TRIES  8u
#define QUIET       50u                     // blocks a released phone may stay silent
#define STALL       4300u                   // frames, 20 s: a connection with nothing new from the phone is released
#define SETTLE      (15ull * HZ)            // from registration to the settings: earlier, the phone refuses them
#define RETRY       (30ull * HZ)
#define TRIES       8u

#define MSG         251u                    // the longest layer 3 message
#define PENDING     4u

enum { L1_CONFIGURE = 0x02, L1_STOP = 0x03, L1_ACCESS = 0x0C, L1_NEIGHBOUR = 0x11, L1_SEND = 0x1B, L1_QUALITY = 0x24,
       L1_CANCEL = 0x26, L1_OWN_BCCH = 0x45,
       L1_SCAN = 0x55, L1_SEARCH = 0x56, L1_SCAN_CAMPED = 0x57,
       L1_BLOCK = 0x80, L1_QUALITY_IS = 0x82, L1_LEVEL = 0x83, L1_ACCESS_SENT = 0x84, L1_WANT_BLOCK = 0x86,
       L1_CONFIGURED = 0x89, L1_NOT_FOUND = 0x8A, L1_LEVELS = 0x8B,
       L1_CONTROL_SENT = 0x90, L1_WANT_PACKET = 0xA1, L1_CANCELLED = 0xA3 };
// over 0xFD
enum { PD = 0xFD, PD_MCU = 0x25, PD_DSP = 0x0A, PD_SEND = 0x01, PD_BLOCK = 0x80, PD_SENT = 0x81, PD_DOWN_NOTE = 0x82 };
enum { CH_SCH = 0x40, CH_BCCH = 0x50, CH_CCCH = 0x60, CH_SACCH = 0x70, CH_SDCCH = 0x80, CH_PACKET = 0x91,
       CH_SACCH_TCH = 0xA0 };
enum { IDLE, SEARCH, CAMPED, DEDICATED, PACKET };
// a configuration's octets, as far as they are known
enum { C_SUB = 3, C_QUARTERS = 4, C_SLOT = 6, C_CHANNEL = 7, C_BLOCKS = 8, C_FLAGS = 12, C_START = 14, C_PHASE = 16,
       C_FRAMES = 17, C_DOWN_SLOTS = 20, C_UP_SLOTS = 21, C_TURN = 24, C_DOWN_FLOW = 29, C_SINGLE = 30,
       C_UP_FLOW = 32 };
// C_CHANNEL; ON_CCCH + 0-8: one paging group
enum { ON_CCCH = 0x10, ON_ALL_CCCH = 0x1A, ON_PACKET = 0x23, ON_SDCCH = 0x80 };
enum { SMS_NONE, SMS_LINK, SMS_CP_ACK, SMS_RP_ACK };

uint32_t g_net_signal;                      // the cell's level at the phone, -dBm; 0: LEVEL
uint32_t g_net_settings;                    // NET_SEND: the phone is to get the settings; NET_SENT: it has taken them

struct link {                               // one side of a data link, 44.006
    uint8_t sapi, up, vs, vr;
    uint8_t ua, rr, f, sabm;                // owed: UA, RR, the F bit; our SABM is out
    uint8_t info[20];                       // the SABM's message, which the UA repeats
    uint32_t ninfo, timer, tries;
    uint8_t tx[4][MSG];                     // messages to send
    uint32_t len[4], n, at, out;            // ... how far the first is acknowledged, and what is out
    uint8_t rx[MSG];
    uint32_t nrx;
};

static struct {
    // layer 1
    int mode;
    uint8_t mcu, dsp;                       // the objects of the phone's requests
    uint64_t next;                          // the end of the frame on the air
    uint32_t shift;                         // the phone's frame count less the cell's
    uint32_t quarter;                       // its place in the frame, in quarter bits
    uint16_t list[80];
    uint32_t nlist, ilist, waited;
    uint8_t pending[PENDING][50];           // configurations with a starting time
    uint32_t npending;
    int bcch, own_bcch, si13, ccch_all, ccch;               // blocks to hear
    uint32_t period, phase, sub;
    int access, access_at;                  // an access burst to send, at a frame
    uint32_t access_wait, access_frame;
    uint8_t access_ref;
    uint8_t up[2][BLOCK];                   // the phone's next blocks: SDCCH, SACCH
    int have[2];
    uint8_t packet_c[50];                   // the packet channel's configuration, and what waits to be sent there:
    uint8_t control[4][BLOCK], data[4][BLOCK];
    uint32_t ncontrol, ndata;
    int primed, granted_up;                 // data was asked for; the next block is the phone's
    uint8_t down_flow;
    // the network
    int grant;                              // an answer to an access burst to send
    uint32_t grant_after;
    uint8_t granted[BLOCK];
    int on, releasing, gone;                // the one connection
    uint32_t quiet, nsacch, stalled;
    struct link link[2];                    // signalling, short messages
    uint8_t identity[9];                    // the phone's IMSI as it gave it, after its length
    int registered;
    uint32_t page, part, tries;
    int sms;
    uint8_t sms_ti, sms_ref;
    uint64_t sms_at;
} g;

// The settings, from "100": OMA client provisioning, sent as a WAP push to port 2948 in two messages. The phone saves
// only an authenticated document: MAC is the HMAC-SHA1 of the document with the SIM's IMSI (its file less the length)
// as the key, to be made again when the document or the IMSI changes.
#define NAME        "\x03MiSTer Internet"
#define PARM(n, v)  "\x87" n "\x06" v "\x00\x01"
static const char DOCUMENT[] =
    "\x03\x0b\x6a\x00" "\xc5\x46\x01"
    "\xc6\x56\x01" PARM("\x07", NAME) "\x01"                                        // the set's name
    // the access point, over GPRS
    "\xc6\x55\x01" PARM("\x11", "\x03NA") "\x87\x10\x06\xab\x01" PARM("\x07", "\x03MiSTer")
        PARM("\x08", "\x03internet") "\x87\x09\x06\x89\x01" "\x87\x14\x01" "\x01"
    "\xc6\x00\x01\x55\x01" PARM("\x36", "\x03w2") PARM("\x22", "\x03NA")            // the browser, with no proxy
        "\xc6\x59\x01" PARM("\x3a", "\x03http://example.com/") "\x87\x1c\x01" "\x01\x01"
    "\x01";
#define MAC         "7C4326A7104E679A52414440581150B1B27DA7EF"
static const char PUSH[] = "\x01\x06\x2f\x1f\x2d\xb6\x91\x80\x92" MAC;             // with the 0 that ends it
#define PUSH_LEN    (sizeof PUSH + sizeof DOCUMENT - 1u)
#define PART_LEN    128u                    // 140 less the ports and the part's number
#define PARTS       ((PUSH_LEN + PART_LEN - 1u) / PART_LEN)

static uint32_t frame_now(void) { return (uint32_t)(g_now / FRAME % HYPERFRAME); }
static uint32_t phone_frame(uint32_t f) { return (f + g.shift) % HYPERFRAME; }

// ---- the link (44.006): one message of up to 20 octets in the air at a time

static void frame(uint8_t *f, uint32_t address, uint32_t control, const uint8_t *info, uint32_t n, int more)
{
    memset(f, 0x2B, BLOCK);
    f[0] = (uint8_t)address;
    f[1] = (uint8_t)control;
    f[2] = (uint8_t)(n << 2 | (more ? 2u : 0u) | 1u);
    memcpy(f + 3, info, n);
}

static void link_clear(struct link *l)
{
    l->vs = l->vr = l->rr = l->f = 0;
    l->n = l->at = l->out = l->timer = l->tries = l->nrx = 0;
}

static void link_send(struct link *l, const uint8_t *m, uint32_t n)
{
    if (!l->up || l->n == 4u || n > MSG)
        return;
    memcpy(l->tx[l->n], m, n);
    l->len[l->n++] = n;
}

static int link_idle(const struct link *l) { return !l->n && !l->ua && !l->rr && !l->sabm; }

static void link_info(struct link *l, uint8_t *f, uint32_t ns, int poll)
{
    uint32_t left = l->len[0] - l->at, n = left > 20u ? 20u : left;

    frame(f, l->sapi << 2 | 3u, (uint32_t)l->vr << 5 | (poll ? 0x10u : 0u) | ns << 1, l->tx[0] + l->at, n, left > 20u);
    l->out = n;
    l->timer = 0;
    l->rr = 0;
}

static int link_tx(struct link *l, uint8_t *f)          // 0: nothing to say
{
    if (l->ua) {
        frame(f, l->sapi << 2 | 1u, 0x63u | (l->f ? 0x10u : 0u), l->info, l->ninfo, 0);
        l->ua = l->f = 0;
        return 1;
    }
    if (l->sabm) {
        if (l->timer++ % 3u || l->tries > 5u)
            return 0;
        l->tries++;
        frame(f, l->sapi << 2 | 3u, 0x3F, 0, 0, 0);
        return 1;
    }
    if (l->up && l->out) {
        if (++l->timer > 2u && l->tries < 5u) {         // no answer: again
            l->tries++;
            link_info(l, f, (l->vs + 7u) & 7u, 1);
            return 1;
        }
    } else if (l->up && l->n) {
        link_info(l, f, l->vs, 0);
        l->vs = (l->vs + 1u) & 7u;
        return 1;
    }
    if (l->rr) {
        frame(f, l->sapi << 2 | 1u, (uint32_t)l->vr << 5 | (l->f ? 0x10u : 0u) | 1u, 0, 0, 0);
        l->rr = l->f = 0;
        return 1;
    }
    return 0;
}

static void link_ack(struct link *l, uint32_t nr)
{
    if (!l->out || nr != l->vs)
        return;
    l->at += l->out;
    l->out = l->timer = l->tries = 0;
    if (l->at < l->len[0])
        return;
    l->at = 0;
    l->n--;
    for (uint32_t i = 0; i < l->n; i++) {
        memcpy(l->tx[i], l->tx[i + 1], l->len[i + 1]);
        l->len[i] = l->len[i + 1];
    }
}

// ---- the network's side of a connection (44.018, 24.008, 24.011)

enum { P_MOBILITY = 5, P_RADIO = 6, P_SMS = 9 };        // the protocols, and their messages
enum { DETACH = 0x01, LOCATION_UPDATE = 0x08, SERVICE_REQUEST = 0x24 };
enum { PAGING_RESPONSE = 0x27 };
enum { CP_DATA = 0x01, CP_ACK = 0x04, CP_ERROR = 0x10, RP_ACK = 2 };

static void release(void)
{
    static const uint8_t m[] = { 0x06, 0x0D, 0x00 };

    link_send(&g.link[0], m, sizeof m);
    g.releasing = 1;
}

static void sms_failed(void)
{
    g.sms = SMS_NONE;
    g.sms_at = g_now + RETRY;
    if (++g.tries == TRIES)
        mlog("network: the phone does not take the settings");
}

static void sms_send(void)                  // the next part of the settings
{
    static uint8_t m[MSG];
    uint32_t at = g.part * PART_LEN, n = PUSH_LEN - at < PART_LEN ? PUSH_LEN - at : PART_LEN, k = 0;
    int last = g.part + 1u == PARTS;
    const uint8_t head[] = { (uint8_t)(g.sms_ti << 4 | P_SMS), CP_DATA, 0,
        0x01, ++g.sms_ref, 0x03, 0x81, 0x01, 0xF0, 0x00, 0,                                         // RP-DATA from 100
        (uint8_t)(0x40u | (last ? 4u : 0u)), 0x03, 0x81, 0x01, 0xF0, 0x00, 0x04,        // SMS-DELIVER from 100, 8 bits
        0x50, 0x10, 0x10, 0x00, 0x00, 0x00, 0x00, (uint8_t)(12u + n),                               // 1 Jan 2005
        11, 0x05, 0x04, 0x0B, 0x84, 0x23, 0xF0, 0x00, 0x03, 0x01, PARTS, (uint8_t)(g.part + 1u) };  // to port 2948

    memcpy(m, head, sizeof head);
    k = sizeof head;
    m[2] = (uint8_t)(k + n - 3u);           // what follows each of the two lengths
    m[10] = (uint8_t)(k + n - 11u);
    for (uint32_t i = 0; i < n; i++, at++)
        m[k++] = (uint8_t)(at < sizeof PUSH ? PUSH[at] : DOCUMENT[at - sizeof PUSH]);
    link_send(&g.link[1], m, k);
    g.sms = SMS_CP_ACK;
}

static void sms_message(const uint8_t *m, uint32_t n)
{
    uint8_t ack[2] = { (uint8_t)(g.sms_ti << 4 | P_SMS), CP_ACK };

    if (n < 2)
        return;
    if (m[1] == CP_ACK && g.sms == SMS_CP_ACK) {
        g.sms = SMS_RP_ACK;
    } else if (m[1] == CP_DATA && n > 4 && (g.sms == SMS_RP_ACK || g.sms == SMS_CP_ACK)) {
        link_send(&g.link[1], ack, 2);
        if ((m[3] & 7u) != RP_ACK) {
            mlog("network: settings refused, cause %02x", n > 6 ? m[6] : 0u);
            sms_failed();
            release();
        } else if (++g.part < PARTS) {
            g.sms_ti = (g.sms_ti + 1u) % 7u;
            sms_send();
        } else {
            g.sms = SMS_NONE;
            g_net_settings = NET_SENT;
            mlog("network: the phone has the settings");
            release();
        }
    } else if (m[1] == CP_ERROR) {
        sms_failed();
        release();
    }
}

static void register_phone(const uint8_t *m, uint32_t n)
{
    static const uint8_t accept[] = { 0x05, 0x02, LAI };
    // "MiSTer", full and short
    static const uint8_t name[] = { 0x05, 0x32, 0x43, 7, 0x86, 0xCD, 0xF4, 0x94, 0x5A, 0x96, 0x03,
                                    0x45, 7, 0x86, 0xCD, 0xF4, 0x94, 0x5A, 0x96, 0x03 };

    if (n > 10 && m[9] <= sizeof g.identity - 1u && 10u + m[9] <= n && (m[10] & 7u) == 1u) {
        g.identity[0] = m[9];
        memcpy(g.identity + 1, m + 10, m[9]);
    }
    link_send(&g.link[0], accept, sizeof accept);
    link_send(&g.link[0], name, sizeof name);
    release();
    if (!g.registered)
        g.sms_at = g_now + SETTLE;
    g.registered = 1;
    mlog("network: the phone is registered");
}

static void message(uint32_t sapi, const uint8_t *m, uint32_t n)
{
    static const uint8_t refuse[] = { 0x05, 0x22, 32 };     // service option not supported
    uint32_t type = n > 1 ? m[1] & 0x3Fu : 0;

    if (n < 2)
        return;
    g.stalled = 0;
    if (sapi == 3u && (m[0] & 15u) == P_SMS) {
        sms_message(m, n);
    } else if ((m[0] & 15u) == P_MOBILITY && type == LOCATION_UPDATE) {
        register_phone(m, n);
    } else if ((m[0] & 15u) == P_MOBILITY && type == DETACH) {     // switched off
        g.registered = 0;
        release();
    } else if ((m[0] & 15u) == P_MOBILITY && type == SERVICE_REQUEST) {
        link_send(&g.link[0], refuse, sizeof refuse);
        release();
    } else if ((m[0] & 15u) == P_RADIO && m[1] == PAGING_RESPONSE) {
        g.page = 0;
        if (g_net_settings != NET_SEND) {
            release();
            return;
        }
        g.part = 0;                         // the phone puts the parts together only from one set
        g.sms = SMS_LINK;
        g.sms_ti = 0;
        g.link[1].sabm = 1;
    }
}

static void link_rx(struct link *l, const uint8_t *f, uint32_t max)  // a frame from the phone, up to max octets in it
{
    uint32_t c = f[1], n = f[2] >> 2 > max ? max : f[2] >> 2, poll = c >> 4 & 1u;
    uint8_t m[20];

    if (!(c & 1u)) {                        // information
        if (!l->up)
            return;
        link_ack(l, c >> 5);
        l->rr = 1;
        l->f |= (uint8_t)poll;
        if ((c >> 1 & 7u) != l->vr)
            return;
        l->vr = (l->vr + 1u) & 7u;
        if (l->nrx + n <= MSG) {
            memcpy(l->rx + l->nrx, f + 3, n);
            l->nrx += n;
        }
        if (f[2] & 2u)
            return;
        n = l->nrx;
        l->nrx = 0;
        message(l->sapi, l->rx, n);
    } else if ((c & 3u) == 1u) {            // supervisory
        if (!l->up)
            return;
        link_ack(l, c >> 5);
        if (poll)
            l->rr = l->f = 1;
    } else if ((c & 0xEFu) == 0x2F) {       // SABM
        int again = l->up && n == l->ninfo;

        for (uint32_t i = 0; again && i < n; i++)
            again = l->info[i] == f[3 + i];
        l->ua = 1;
        if (!again) {
            link_clear(l);
            l->up = 1;
            l->sabm = 0;
            memcpy(l->info, f + 3, n);
            l->ninfo = n;
        }
        l->f = (uint8_t)poll;
        if (!again) {
            memcpy(m, f + 3, n);
            message(l->sapi, m, n);
        }
    } else if ((c & 0xEFu) == 0x43) {       // DISC
        link_clear(l);
        l->up = 0;
        l->ninfo = 0;
        l->ua = 1;
        l->f = (uint8_t)poll;
        if (l->sapi == 0)
            g.gone = 1;
    } else if ((c & 0xEFu) == 0x63 && l->sabm) {            // UA to our SABM
        link_clear(l);
        l->sabm = 0;
        l->up = 1;
        if (g.sms == SMS_LINK)
            sms_send();
    } else if ((c & 0xEFu) == 0x0F && l->sabm) {            // DM: it will not
        l->sabm = 0;
        sms_failed();
        release();
    }
}

static void connection_end(void)
{
    if (g.sms != SMS_NONE)
        sms_failed();
    g.on = 0;
}

// ---- the cell's blocks (44.018)

static void broadcast(uint32_t f, uint8_t *b)               // the system information whose turn it is
{
    static const uint8_t access[3] = { 0x95, 0, 0 };        // 4 more tries; not barred, all classes
    static const uint8_t si2[2] = { 0x06, 0x1A }, si3[] = { 0x06, 0x1B, 0, 1, LAI, 0x48, 0, 0, 0x2F, 0x45, 0 },
                         si4[] = { 0x06, 0x1C, LAI, 0x45, 0 };
    uint32_t turn = f / 51u % 8u;

    memset(b, 0x2B, BLOCK);
    if (turn == 0 || turn == 5) {           // 1: the cell's carrier
        b[0] = 21u << 2 | 1u;
        b[1] = 0x06;
        b[2] = 0x19;
        memset(b + 3, 0, 16);
        b[3 + 15 - (ARFCN - 1u) / 8u] = 1u << (ARFCN - 1u) % 8u;
        memcpy(b + 19, access, 3);
    } else if (turn == 4) {
        gprs_broadcast(b);
    } else if (turn == 1) {                 // 2: no neighbours
        b[0] = 22u << 2 | 1u;
        memcpy(b + 1, si2, 2);
        memset(b + 3, 0, 16);
        b[19] = 0xFF;
        memcpy(b + 20, access, 3);
    } else if (turn == 2 || turn == 6) {    // 3: cell 1; one block for grants, paging over two multiframes
        b[0] = 18u << 2 | 1u;
        memcpy(b + 1, si3, sizeof si3);
        memcpy(b + 16, access, 3);
        b[19] = 0x2C;                       // there is packet data, in system information 13
    } else {                                // 4
        b[0] = 12u << 2 | 1u;
        memcpy(b + 1, si4, sizeof si4);
        memcpy(b + 10, access, 3);
        b[13] = 0x01;                       // as in 3
    }
}

static int paging_block(uint32_t f, uint32_t k)             // is block k the phone's own? 45.002 6.5.2
{
    uint32_t digits = 0, group;

    for (uint32_t i = 0, n = g.identity[0]; i < 4u && n; i++) {     // the last three digits, from the end
        uint32_t d = i & 1u ? g.identity[n - i / 2u] & 15u : g.identity[n - i / 2u] >> 4;
        static const uint8_t weight[4] = { 1, 10, 100, 0 };
        uint32_t odd = g.identity[1] >> 3 & 1u;

        digits += odd ? d * weight[i] : i ? d * weight[i - 1u] : 0;
    }
    group = digits % 16u;
    return k == 1u + group % 8u && f / 51u % 2u == group / 8u;
}

static void common(uint32_t f, uint32_t k, uint8_t *b)      // paging and grants
{
    static const uint8_t none[] = { 5u << 2 | 1u, 0x06, 0x21, 0x00, 0x01, 0xF0 };

    if (g.page && paging_block(f, k) && !--g.page) {
        mlog("network: no answer to a page");
        sms_failed();
    }
    if (g.page && paging_block(f, k)) {
        memset(b, 0x2B, BLOCK);
        b[0] = (uint8_t)((4u + g.identity[0]) << 2 | 1u);
        memcpy(b + 1, none + 1, 3);
        memcpy(b + 4, g.identity, g.identity[0] + 1u);
    } else if (g.grant && (f + HYPERFRAME - g.grant_after) % HYPERFRAME < HYPERFRAME / 2u) {
        g.grant = 0;
        memcpy(b, g.granted, BLOCK);
    } else if (!g.on && paging_block(f, k) && gprs_page(f, b)) {
        ;                                   // the block is its answer
    } else {
        memset(b, 0x2B, BLOCK);
        memcpy(b, none, sizeof none);
    }
}

static void access_burst(uint32_t f, uint8_t ref)
{
    const uint8_t m[12] = { 11u << 2 | 1u, 0x06, 0x3F, 0x00, 0x40u | SDCCH_TN, TSC << 5 | ARFCN >> 8, ARFCN & 255u, ref,
                            (uint8_t)(f / 1326u % 32u << 3 | f % 51u >> 3), (uint8_t)(f % 51u << 5 | f % 26u), 0, 0 };

    if (g.on) {
        if (g.grant)
            return;                         // a repeat before the answer
        connection_end();                   // the phone listens here again: it has left that connection
    }
    if (gprs_access(f, ref, g.granted)) {
        g.grant = 1;
        g.grant_after = (f + GRANT_WAIT) % HYPERFRAME;
        return;
    }
    memset(g.granted, 0x2B, BLOCK);
    memcpy(g.granted, m, sizeof m);
    g.grant = 1;
    g.grant_after = (f + GRANT_WAIT) % HYPERFRAME;
    g.on = 1;
    g.releasing = g.gone = 0;
    g.quiet = g.nsacch = g.stalled = 0;
    g.sms = SMS_NONE;
    for (uint32_t i = 0; i < 2; i++) {
        link_clear(&g.link[i]);
        g.link[i].sapi = i ? 3 : 0;
        g.link[i].up = g.link[i].ua = g.link[i].sabm = 0;
        g.link[i].ninfo = 0;
    }
}

static void dedicated_down(uint8_t *b)
{
    if (!link_tx(&g.link[0], b) && !link_tx(&g.link[1], b))
        frame(b, 1, 3, 0, 0, 0);
    if ((g.gone && link_idle(&g.link[0])) || (g.releasing && link_idle(&g.link[0]) && ++g.quiet > QUIET))
        connection_end();
}

static void slow_down(uint8_t *b)           // system information 5 and 6
{
    static const uint8_t si5[18] = { 0x06, 0x1D }, si6[11] = { 0x06, 0x1E, 0, 1, LAI, 0x2F, 0xFF };
    int six = g.nsacch++ & 1u;

    memset(b, 0x2B, BLOCK);
    b[0] = 5;                               // power, timing
    b[1] = 0;
    b[2] = 3;
    b[3] = 3;
    b[4] = (uint8_t)((six ? sizeof si6 : sizeof si5) << 2 | 1u);
    memcpy(b + 5, six ? si6 : si5, six ? sizeof si6 : sizeof si5);
}

static void uplink(const uint8_t *f, uint32_t max)
{
    uint32_t sapi = f[0] >> 2 & 7u;

    if (g.on && (f[0] & 1u) && (sapi == 0 || sapi == 3u)) {
        g.quiet = 0;
        link_rx(&g.link[sapi == 3u], f, max);
    }
}

// ---- layer 1

static void tell(uint32_t msg, const uint8_t *b, uint32_t n) { dsp_radio(0xF0, g.mcu, g.dsp, msg, b, n); }

static void put_frame(uint8_t *to, uint32_t f)
{
    to[0] = (uint8_t)(f >> 16);
    to[1] = (uint8_t)(f >> 8);
    to[2] = (uint8_t)f;
}

static void tell_block(uint32_t channel, uint32_t f, const uint8_t *b, uint32_t n)
{
    uint8_t m[10 + BLOCK] = { (uint8_t)channel, BSIC, 0, 0, 0, 0, ARFCN >> 8, ARFCN & 255u };

    put_frame(m + 3, phone_frame(f));
    memcpy(m + 10, b, n);
    tell(L1_BLOCK, m, sizeof m);
}

static uint8_t level(void)                  // dBm, as a signed byte
{
    return (uint8_t)-(int)(g_net_signal && g_net_signal <= 110u ? g_net_signal : LEVEL);
}

static void tell_level(void)
{
    const uint8_t v = level(), m[] = { 0, 1, v, v, ARFCN >> 8, ARFCN & 255u };

    tell(L1_LEVEL, m, sizeof m);
}

static void scan(uint32_t bands)
{
    uint8_t m[162];

    memset(m, 0, sizeof m);
    for (uint32_t i = 5; i < sizeof m; i += 4u)
        m[i] = 0x80;                        // nothing there
    if (bands & 1u) {
        m[2] = ARFCN >> 8;
        m[3] = ARFCN & 255u;
        m[5] = level();
    }
    tell(L1_LEVELS, m, sizeof m);
}

static void search(uint32_t f)      // the frame that ended: the cell's SCH after its FCCH, or 12 frames of nothing
{
    uint32_t a = g.list[g.ilist];

    g.waited++;
    if (a == ARFCN && f % 51u % 10u == 1u && f % 51u != 50u && g.waited >= 2u) {
        uint32_t t1 = f / 1326u, t2 = f % 26u, t3 = (f % 51u - 1u) / 10u;
        const uint8_t s[4] = { (uint8_t)(BSIC << 2 | t1 >> 9), (uint8_t)(t1 >> 1),
                               (uint8_t)(t1 << 7 | t2 << 2 | t3 >> 1),
                               (uint8_t)(t3 & 1u) };

        tell_block(CH_SCH, f, s, sizeof s);
    } else if (g.waited < 12u) {
        return;
    } else {
        const uint8_t m[4] = { (uint8_t)(a >> 8), (uint8_t)a, 0, 0 };

        tell(L1_NOT_FOUND, m, sizeof m);
    }
    g.waited = 0;
    if (++g.ilist >= g.nlist)
        g.mode = IDLE;
}

static void camped(uint32_t f)
{
    static const uint8_t start[9] = { 6, 12, 16, 22, 26, 32, 36, 42, 46 };
    uint32_t t = f % 51u, first = (f + HYPERFRAME - 3u) % HYPERFRAME, k;
    uint8_t b[BLOCK];

    if (t == 5u && (g.bcch || g.own_bcch || (g.si13 && first / 51u % 8u == 4u))) {
        if (first / 51u % 8u == 4u)
            g.si13 = 0;
        broadcast(first, b);
        tell_block(CH_BCCH, first, b, BLOCK);
        return;
    }
    for (k = 0; k < 9u && start[k] + 3u != t; k++)
        ;
    if (k == 9u || !(g.ccch_all || (g.ccch == (int)k && phone_frame(first) / 51u % g.period == g.phase)))
        return;
    common(first, k, b);
    tell_block(CH_CCCH, first, b, BLOCK);
    if (!g.ccch_all || !k)
        tell_level();
}

static void access_frame(uint32_t f)
{
    uint8_t m[4] = { g.access_ref };

    if (g.access_at) {
        if ((phone_frame(f) & 0xFFFFu) != g.access_frame)
            return;
        g.access_at = 0;
    }
    if (g.access_wait) {
        g.access_wait--;
        return;
    }
    g.access = 0;
    access_burst(f, g.access_ref);
    put_frame(m + 1, phone_frame(f));
    tell(L1_ACCESS_SENT, m, sizeof m);
}

static void dedicated(uint32_t f)           // SDCCH/8 (45.002 table 3); the phone's blocks 15 frames after the cell's
{
    static const uint8_t want = CH_SDCCH;
    uint32_t t = f % 51u, odd = f / 51u % 2u, start = (f + HYPERFRAME - 3u) % HYPERFRAME, ahead = (f + 9u) % HYPERFRAME;
    uint32_t s = g.sub, slow = 32u + s % 4u * 4u + 3u;
    uint8_t b[BLOCK];

    if (t == s * 4u + 3u && g.on) {
        dedicated_down(b);
        tell_block(CH_SDCCH, start, b, BLOCK);
    }
    if (t == slow && odd == s / 4u && g.on) {
        slow_down(b);
        tell_block(CH_SACCH, start, b, BLOCK);
        tell_level();
    }
    if (ahead % 51u == s * 4u + 15u)
        tell(L1_WANT_BLOCK, &want, 1);
    if (start % 51u == s * 4u + 15u && g.have[0]) {
        g.have[0] = 0;
        uplink(g.up[0], 20);
    }
    // the slow channel up: 47 for 0 and 4, then 0, 4, 8 of the next multiframe
    if (start % 51u == (s % 4u ? s % 4u * 4u - 4u : 47u) && (start / 51u % 2u ^ (s % 4u ? 1u : 0u)) == s / 4u &&
        g.have[1]) {
        g.have[1] = 0;
        uplink(g.up[1] + 2, 18);            // after the power and timing
    }
}

static void packet_note(uint32_t msg, uint32_t flags, uint32_t f, uint32_t slots)
{
    uint8_t m[6] = { (uint8_t)flags, 0, 0, 0, 0, 0 };

    put_frame(m + 1, phone_frame(f));
    for (; slots; slots &= slots - 1u)
        m[5]++;
    m[5] = m[5] ? m[5] : 1;
    dsp_radio(PD, PD_MCU, PD_DSP, msg, m, sizeof m);
}

static void want_packet(uint32_t phone_f)
{
    uint8_t m[4] = { 0 };

    put_frame(m + 1, phone_f);
    tell(L1_WANT_PACKET, m, sizeof m);
}

static void pop(uint8_t (*q)[BLOCK], uint32_t *n)
{
    for (uint32_t i = 1; i < *n; i++)
        memcpy(q[i - 1u], q[i], BLOCK);
    --*n;
}

static void tell_data(uint32_t f, const uint8_t *b)
{
    uint8_t m[10 + BLOCK] = { CH_PACKET, BSIC, 0, 0, 0, 0, ARFCN >> 8, ARFCN & 255u };

    put_frame(m + 3, phone_frame(f));
    memcpy(m + 10, b, BLOCK);
    dsp_radio(PD, PD_MCU, PD_DSP, PD_BLOCK, m, sizeof m);
}

static void packet(uint32_t f)      // the packet channel: at a block's end the phone's block goes, the network's comes
{
    const uint8_t *c = g.packet_c;
    uint32_t first = (f + HYPERFRAME - 3u) % HYPERFRAME;
    int sends = c[C_UP_FLOW] >> 7;          // it has a flow of its own
    uint8_t b[BLOCK], more[BLOCK];

    if (sends && !g.primed) {
        packet_note(PD_SENT, 1, f, c[C_UP_SLOTS]);
        g.primed = 1;
    }
    if (!gprs_block_end(f % 52u))
        return;
    if (g.ncontrol) {
        uint32_t at = phone_frame(first);
        const uint8_t m[6] = { 1, 0, (uint8_t)(at >> 8), (uint8_t)at, g.control[0][0], g.control[0][1] };

        gprs_up(g.control[0]);
        tell(L1_CONTROL_SENT, m, sizeof m);
        pop(g.control, &g.ncontrol);
    } else if (g.granted_up && g.ndata) {
        gprs_up(g.data[0]);
        pop(g.data, &g.ndata);
        packet_note(PD_SENT, 0x11, f, c[C_UP_SLOTS]);
    }
    g.granted_up = 0;
    gprs_down(b);
    if (b[0] >> 6)
        tell_block(CH_PACKET, first, b, BLOCK);
    else
        tell_data(first, b);
    for (uint32_t i = 0; i < 3u && gprs_more(more); i++)
        tell_data(first, more);
    if (c[C_TURN] & 0x80u && (b[0] & 7u) == (c[C_TURN] >> 4 & 7u)) {
        want_packet(phone_frame(first));
        g.granted_up = sends;
    }
}

static void configure_packet(const uint8_t *c)
{
    uint8_t down = c[C_DOWN_FLOW] & 0x20u ? c[C_DOWN_FLOW] : 0;

    // else the same flow, back from the broadcast
    if (!g.primed || g.packet_c[C_SLOT] != c[C_SLOT] || g.packet_c[C_UP_FLOW] != c[C_UP_FLOW])
        g.ncontrol = g.ndata = g.primed = 0;
    memcpy(g.packet_c, c, sizeof g.packet_c);
    g.mode = PACKET;
    g.access = g.granted_up = 0;
    if (down && down != g.down_flow)
        packet_note(PD_DOWN_NOTE, 0, frame_now(), c[C_DOWN_SLOTS]);
    g.down_flow = down;
}

static void configure(const uint8_t *c)     // the timing moves by quarter bits (625 a slot, 5000 a frame) and frames
{
    uint32_t quarters = (uint32_t)c[C_QUARTERS] << 8 | c[C_QUARTERS + 1];
    uint32_t frames = ((uint32_t)c[C_FRAMES] << 16 | (uint32_t)c[C_FRAMES + 1] << 8 | c[C_FRAMES + 2]) % HYPERFRAME;
    int made = quarters && quarters % 625u == 0 && g.quarter % 625u == 0 &&
               ((c[C_SLOT] & 7u) * 625u + 5000u - g.quarter) % 5000u != quarters % 5000u;   // on that slot already

    if (!made) {
        g.quarter += quarters % 5000u;
        g.shift = (g.shift + frames + (g.quarter >= 5000u ? HYPERFRAME - 1u : 0u)) % HYPERFRAME;
        g.quarter %= 5000u;
    }
    g.bcch = c[C_BLOCKS] == CH_BCCH;
    g.ccch_all = 0;
    g.ccch = -1;
    if (c[C_BLOCKS] == CH_CCCH) {
        if (c[C_CHANNEL] == ON_ALL_CCCH || c[C_FLAGS] & 0x10u)
            g.ccch_all = 1;
        else if (c[C_CHANNEL] >= ON_CCCH && c[C_CHANNEL] < ON_CCCH + 9)
            g.ccch = c[C_CHANNEL] - ON_CCCH;
        g.period = c[C_SUB] ? c[C_SUB] : 1;
        g.phase = c[C_PHASE];
        g.ncontrol = g.ndata = g.primed = g.granted_up = g.down_flow = 0;   // whatever flow there was is over
    }
    if (c[C_CHANNEL] == ON_SDCCH) {
        g.mode = DEDICATED;
        g.sub = c[C_SUB] & 7u;
        g.access = g.have[0] = g.have[1] = 0;
    } else if (c[C_CHANNEL] == ON_PACKET) {
        configure_packet(c);
    } else {
        g.mode = CAMPED;
    }
}

static void configured(const uint8_t *c, int at_time)
{
    uint8_t m = c[C_FLAGS] >> 6 & 1u;

    // a single block to send
    if (at_time && c[C_CHANNEL] == ON_PACKET && c[C_SINGLE] & 0x80u && !(c[C_UP_FLOW] & 0x80u) && !(c[C_TURN] & 0x80u))
        want_packet((phone_frame(frame_now()) + HYPERFRAME - 3u) % HYPERFRAME);
    tell(L1_CONFIGURED, &m, 1);
    configure(c);
}

static void configure_request(const uint8_t *r, uint32_t n)
{
    uint8_t c[50];

    memset(c, 0, sizeof c);
    memcpy(c, r + 10, n - 10u < sizeof c ? n - 10u : sizeof c);
    if (c[C_FLAGS] & 4u) {                 // a starting time
        uint32_t at = ((uint32_t)c[C_START] << 8 | c[C_START + 1]) % START_MOD,
                 now = phone_frame(frame_now()) % START_MOD;
        uint32_t ahead = (at + START_MOD - now) % START_MOD;

        if (ahead && ahead < START_AHEAD) {
            if (c[C_CHANNEL] == ON_PACKET)
                g.access = 0;               // the access is answered
            if (g.npending < PENDING)
                memcpy(g.pending[g.npending++], c, sizeof c);
            return;
        }
    }
    g.npending = 0;                         // one made at once drops those that wait
    configured(c, 0);
}

static void stop(void)
{
    g.mode = IDLE;
    g.bcch = g.own_bcch = g.ccch_all = g.access = 0;
    g.ccch = -1;
    g.nlist = g.npending = g.ncontrol = g.ndata = 0;
    g.primed = g.granted_up = g.down_flow = g.si13 = 0;
}

int net_request(const uint8_t *r, uint32_t n)
{
    if (n < 10u)
        return 0;
    if (r[3] == PD) {
        if (r[9] == PD_SEND && n >= 12u + BLOCK && r[11] == CH_PACKET && g.ndata < 4u)
            memcpy(g.data[g.ndata++], r + 12, BLOCK);
        return 1;
    }
    if (r[3] != 0xF0)
        return 0;
    g.mcu = r[7];
    g.dsp = r[6];
    switch (r[9]) {
    case L1_SCAN: case L1_SCAN_CAMPED:
        scan(n > 10u ? r[10] : 1u);
        break;
    case L1_SEARCH:
        g.nlist = g.ilist = g.waited = 0;
        for (uint32_t i = 12; i + 1u < n && g.nlist < 80u && (r[i] & r[i + 1u]) != 0xFF; i += 2u)
            g.list[g.nlist++] = (uint16_t)(r[i] << 8 | r[i + 1u]);
        if (g.nlist) {
            g.mode = SEARCH;
        } else {                            // the start's: nothing remembered. The phone scans once it hears so
            static const uint8_t m[4] = { 0xFF, 0xFF };

            tell(L1_NOT_FOUND, m, sizeof m);
        }
        break;
    case L1_CONFIGURE:
        configure_request(r, n);
        break;
    case L1_STOP:
        stop();
        break;
    case L1_ACCESS:
        if (n < 14u)
            break;
        g.access = 1;
        g.access_at = r[11] == 1 && n >= 16u;
        g.access_ref = r[12];
        g.access_wait = r[13];
        g.access_frame = n >= 16u ? (uint32_t)r[14] << 8 | r[15] : 0;
        break;
    case L1_SEND:
        if (n < 14u + BLOCK)
            break;
        if (r[11] == CH_PACKET) {
            if (g.ncontrol < 4u)
                memcpy(g.control[g.ncontrol++], r + 14, BLOCK);
        } else if (r[11] == CH_SACCH || r[11] == CH_SACCH_TCH) {
            memcpy(g.up[1], r + 12, 2);        // power and timing, then the block
            memcpy(g.up[1] + 2, r + 14, BLOCK - 2u);
            g.have[1] = 1;
        } else {
            memcpy(g.up[0], r + 14, BLOCK);
            g.have[0] = 1;
        }
        break;
    case L1_OWN_BCCH:
        g.own_bcch = n > 10u && r[10] & 1u;
        break;
    case L1_NEIGHBOUR:                      // this very cell: it wants system information 13
        if (n >= 18u && ((uint32_t)r[16] << 8 | r[17]) == ARFCN)
            g.si13 = 1;
        break;
    case L1_QUALITY: {
        const uint8_t m[12] = { 0x70, 0, level() };

        tell(L1_QUALITY_IS, m, sizeof m);
        break;
    }
    case L1_CANCEL:
        g.npending = 0;
        tell(L1_CANCELLED, 0, 0);
        break;
    default:                                // neighbours, power and the like: nothing to do here
        break;
    }
    return 1;
}

void net_run(void)
{
    while (g_now >= g.next) {
        uint32_t f = (uint32_t)((g.next / FRAME + HYPERFRAME - 1u) % HYPERFRAME);       // the frame that ended

        g.next += FRAME;
        if (g.mode == SEARCH)
            search(f);
        else if (g.mode == CAMPED)
            camped(f);
        else if (g.mode == DEDICATED)
            dedicated(f);
        else if (g.mode == PACKET)
            packet(f);
        gprs_run();
        if (g.access && g.mode == CAMPED)
            access_frame(f);
        for (uint32_t i = 0; i < g.npending;) {
            uint8_t c[50];

            memcpy(c, g.pending[i], sizeof c);
            if (((uint32_t)c[C_START] << 8 | c[C_START + 1]) % START_MOD !=
                phone_frame((f + 1u) % HYPERFRAME) % START_MOD) {
                i++;
                continue;
            }
            for (uint32_t k = i + 1u; k < g.npending; k++)
                memcpy(g.pending[k - 1u], g.pending[k], sizeof c);
            g.npending--;
            configured(c, 1);
        }
        if (g_net_settings == NET_SEND && g.registered && g.identity[0] && !g.on && g.mode == CAMPED && !g.page &&
            g.tries < TRIES && g_now >= g.sms_at)
            g.page = PAGE_TRIES + 1u;       // the last one gets its time to be answered
        if (g.on && g.mode != DEDICATED && ++g.quiet > 2000u)       // the phone never came, or left: nine seconds
            connection_end();
        if (g.on && g.mode == DEDICATED && ++g.stalled == STALL)
            release();
        else if (g.on && g.stalled > STALL + STALL / 4u)            // nor does it answer that: the channel falls silent
            connection_end();
    }
}

void net_reset(void)
{
    gprs_reset();
    memset(&g, 0, sizeof g);
    g.ccch = -1;
    g.period = 1;
    g.next = (g_now / FRAME + 1u) * FRAME;
}
