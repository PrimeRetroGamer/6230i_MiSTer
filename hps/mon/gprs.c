// SPDX-License-Identifier: GPL-3.0-or-later
// Packet data (GPRS) behind the cell of net.c: one packet channel, blocks of 23 octets each 20 ms, coding scheme 1: one
// from the phone, up to four to it, as a real 6230i has slots.
//
//     blocks          uplink and downlink flows (TBFs) of numbered blocks, their grants and acknowledgements: TS
//                     44.060, 44.018
//     frames          LLC, unacknowledged and not ciphered: 44.064
//     signalling      attach, routing area, one connection (PDP context) with its address and name server: 24.008
//     packets         SNDCP, not compressed: 44.065. The IPv4 packets go to and from Linux (n6230i_net.h)
//
// Nothing is lost on this air, so the phone's blocks are taken in order only; what it reports as missing is sent again.
#include "dev.h"
#include "cell.h"
#include "../common/n6230i_net.h"

#define DATA        20u                     // a block's, after its three header octets
#define TN          3u                      // the packet channel's slot
#define UP_FLOW     3u                      // the flows' numbers, and the phone's turn to send
#define DOWN_FLOW   1u
#define TURN        5u
#define NO_TURN     7u
#define WINDOW      64u
#define ACK_EVERY   8u                      // blocks from the phone
#define ASK_EVERY   16u                     // and to it
#define ANSWER      16u                     // blocks to wait for a polled answer
#define LINGER      125u                    // blocks a downlink flow stays open with nothing to send
#define SILENT      (5ull * HZ)             // an uplink flow the phone has left
#define STUCK       10u                     // turns: now and then the phone never sends on a flow; left alone, for 5 s
#define SETTLE      (HZ / 5u)               // from an uplink flow to the next: sooner, the phone gets stuck each time
#define UNHEARD     (2ull * HZ)             // a downlink flow the phone does not answer
#define GUARD       (HZ / 10u * 7u)         // the phone stays on after a downlink flow: T3192 and a margin
#define SINGLE      60u                     // frames from a request for a single block to that block
#define FRAME_MAX   1600u
#define SEGMENT     500u                    // the longest LLC information field
#define PTMSI       0xC0000001u
#define AREA        LAI, 0x01               // routing area 1

enum { ASSIGN_DOWN = 0x02, RELEASE = 0x08, ACK_UP = 0x09, ASSIGN_UP = 0x0A, DUMMY = 0x25 };  // control messages, down
enum { CONTROL_ACK = 0x01, ACK_DOWN = 0x02, WANT_UP = 0x05 };                   // and up
enum { WAITING = 1, MISSING };

static struct {
    // the phone's flow
    int up, up_last, up_known;              // open; its last block is here; the phone knows it won the access
    uint32_t up_next, up_unacked, up_final, up_asked, up_turns;     // the last: since it last sent something
    uint64_t up_heard, up_ended;
    int have_tlli;
    uint32_t tlli, want;                    // a request for a flow: blocks until its answer
    int want_down;                          // ... asked for on the downlink flow
    uint8_t frame[FRAME_MAX];
    uint32_t nframe;
    // ours
    int down, down_last;                    // open; its last block is out
    uint32_t down_wait, va, vs, since_poll, polled, idle, tries;
    uint64_t down_heard, down_ended;
    uint8_t sent[128][BLOCK - 1u], state[128];
    uint8_t out[SEGMENT + 6u];              // the frame being sent
    uint32_t nout, at;
    uint8_t queue[4][96];                   // signalling
    uint32_t nqueue, len[4];
    uint32_t nu[16];                        // the next frame's number, by SAPI
    // the connection
    int open;
    uint8_t ti, nsapi, sapi;
    uint8_t up_pkt[N6230I_NET_MTU + 20u], down_pkt[(N6230I_NET_MTU + 3u) & ~3u];
    uint32_t nup, up_seg, ndown, down_at, down_seg, npdu;
} s;

#define NET         ((volatile struct n6230inet *)g_net)

// ---- fields of bits, most significant first. In rest octets H stands for the opposite of the padding's
// bit, and what is not written stays padding

struct bits { uint8_t *p; uint32_t at; };

static struct bits bits(uint8_t *p, uint32_t n)
{
    struct bits w = { p, 0 };

    while (n--)
        *p++ = 0x2B;
    return w;
}

static void add(struct bits *w, uint32_t v, uint32_t n)
{
    for (; n--; w->at++) {
        uint8_t *o = &w->p[w->at / 8u], m = (uint8_t)(0x80u >> w->at % 8u);

        *o = (uint8_t)((*o & ~m) | (v >> n & 1u ? m : 0u));
    }
}

static void high(struct bits *w) { w->p[w->at / 8u] ^= (uint8_t)(0x80u >> w->at % 8u); w->at++; }

static uint32_t get(const uint8_t *p, uint32_t *at, uint32_t n)
{
    uint32_t v = 0;

    for (; n--; ++*at)
        v = v << 1 | (uint32_t)(p[*at / 8u] >> (7u - *at % 8u) & 1u);
    return v;
}

// ---- the cell's side: what its broadcast and common blocks say of packet data

void gprs_broadcast(uint8_t *b)             // system information 13
{
    struct bits w = bits(b + 3, BLOCK - 3u);

    b[0] = 1;
    b[1] = 0x06;
    b[2] = 0x00;
    high(&w);
    add(&w, 0, 3 + 4 + 1 + 1);              // no changes, no packet broadcast channel
    add(&w, 1, 8);                          // the routing area
    add(&w, 0, 1);
    add(&w, 6, 3);                          // any phone may ask
    add(&w, 0, 2);
    add(&w, 1, 2);                          // network mode II
    add(&w, 3, 3);                          // T3168 2 s, T3192 500 ms
    add(&w, 0, 3 + 3 + 1);
    add(&w, 1, 1);                          // control acknowledgements as whole blocks
    add(&w, 6, 4);
    add(&w, 0, 1 + 1 + 4 + 5 + 5 + 1 + 4);
}

static struct bits assignment(uint8_t *b, uint32_t mode, uint32_t f, uint32_t ref)     // an IMMEDIATE ASSIGNMENT's head
{
    const uint8_t m[12] = { 11u << 2 | 1u, 0x06, 0x3F, (uint8_t)mode, 0x08u | TN, TSC << 5 | ARFCN >> 8, ARFCN & 255u,
                            (uint8_t)ref, (uint8_t)(f / 1326u % 32u << 3 | f % 51u >> 3),
                            (uint8_t)(f % 51u << 5 | f % 26u), 0, 0 };
    struct bits w = bits(b + 12, BLOCK - 12u);

    memcpy(b, m, sizeof m);
    high(&w);
    high(&w);
    return w;
}

static void up_open(int known)
{
    s.up = 1;
    s.up_last = 0;
    s.up_known = known;
    s.up_next = s.up_unacked = s.up_final = s.up_asked = s.up_turns = 0;
    s.up_heard = g_now;
    s.have_tlli = known;
    s.nframe = 0;
}

int gprs_access(uint32_t f, uint32_t ref, uint8_t *b)       // a packet access burst: its answer
{
    struct bits w;

    if ((ref & 0xF0u) != 0x70u)
        return 0;
    // Whatever flows it had, it has left. A frame under way goes whole on the next; one that was all sent but not
    // acknowledged is lost, as on a real network.
    s.up = 0;
    s.down = 0;
    s.want = 0;
    s.at = 0;
    w = assignment(b, 0x10, f, ref);
    if (ref & 8u) {                         // a flow at once
        add(&w, 0, 2);
        add(&w, 1, 1);
        add(&w, UP_FLOW, 5);
        add(&w, 0, 2);
        add(&w, TURN, 3);
        add(&w, 0, 1 + 1 + 2 + 1 + 1 + 5 + 1 + 1);
        up_open(0);
    } else {                                // one block, to say what it wants
        uint32_t at = f + SINGLE;

        while (!gprs_block_end((at + 3u) % 52u))
            at++;
        add(&w, 0, 2 + 1 + 1 + 5);
        add(&w, 1, 2);
        add(&w, at / 1326u % 32u, 5);
        add(&w, at % 51u, 6);
        add(&w, at % 26u, 5);
    }
    return 1;
}

int gprs_block_end(uint32_t f52)            // a frame of the 52-multiframe: does it end a block?
{
    return f52 % 13u != 12u && f52 % 13u % 4u == 3u;
}

static int to_send(void);

static void down_open(void)
{
    s.down = 1;
    s.down_last = 0;
    s.down_wait = 8;
    s.va = s.vs = s.since_poll = s.polled = s.idle = s.at = 0;
    s.down_heard = g_now;
    memset(s.state, 0, sizeof s.state);
}

int gprs_page(uint32_t f, uint8_t *b)       // the phone's paging block: a flow for what waits for it
{
    struct bits w;

    if (s.down || s.up || !s.tlli || !to_send() || g_now < s.down_ended + GUARD)
        return 0;
    if (++s.tries > 5u) {                   // it does not listen
        s.nqueue = s.nout = s.ndown = s.tries = 0;
        return 0;
    }
    w = assignment(b, 0x30, f + HYPERFRAME - 1024u, 0x7F);    // a reference no burst of the phone's can match
    add(&w, 1, 2);
    add(&w, s.tlli, 32);
    add(&w, 1, 1);
    add(&w, DOWN_FLOW, 5);
    add(&w, 0, 1 + 1 + 5 + 1);
    add(&w, 1, 1);
    add(&w, 0, 1 + 1 + 1);
    s.want = 0;
    down_open();
    return 1;
}

// ---- frames and signalling

static uint32_t check(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFu;

    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = c >> 1 ^ (c & 1u ? 0xAD85DDu : 0u);
    }
    return c ^ 0xFFFFFFu;
}

static void frame_down(uint32_t sapi, uint32_t n)           // the information is in place: head and check around it
{
    uint32_t nu = s.nu[sapi]++, c;

    s.out[0] = (uint8_t)(0x40u | sapi);
    s.out[1] = (uint8_t)(0xC0u | (nu >> 6 & 7u));
    s.out[2] = (uint8_t)(nu << 2 | 1u);
    c = check(s.out, 3u + n);
    s.out[3u + n] = (uint8_t)c;
    s.out[4u + n] = (uint8_t)(c >> 8);
    s.out[5u + n] = (uint8_t)(c >> 16);
    s.nout = 6u + n;
    s.at = 0;
}

static void signal(const uint8_t *m, uint32_t n)
{
    if (s.nqueue == 4u || n > sizeof s.queue[0])
        return;
    memcpy(s.queue[s.nqueue], m, n);
    s.len[s.nqueue++] = n;
}

static void copy_out(uint32_t slot, const uint8_t *p, uint32_t n)
{
    volatile uint32_t *to = g_net + (PL_NET_UP - PL_NET_BASE + slot * PL_NET_SLOT) / 4u;

    *to++ = n;
    for (uint32_t i = 0; i < n; i += 4u)
        *to++ = le32(p + i);
}

static void hang_up(void)
{
    if (!s.open)
        return;
    s.open = 0;
    s.nup = s.ndown = 0;
    NET->session++;
    mlog("network: the data connection is closed");
}

static void attach(const uint8_t *m, uint32_t n)
{
    uint8_t a[20] = { 0x08, 0x02, 0x01, 0x49, 0x04, AREA };     // GPRS only; the area is checked every 54 minutes
    static const uint8_t id[7] = { 0x18, 5, 0xF4, PTMSI >> 24, PTMSI >> 16 & 255u, PTMSI >> 8 & 255u, PTMSI & 255u };
    uint32_t k = 2, o = 11;

    k += 1u + m[k] + 3u;                    // the capabilities, the type, the listening
    if (k < n)
        k += 1u + m[k] + 6u;                // its identity, its last area
    if (k < n)
        k += 1u + m[k];
    while (k + 1u < n) {                    // the timer it asks for is what it gets
        if (m[k] == 0x17) {
            a[o++] = 0x17;
            a[o++] = m[k + 1u];
            break;
        }
        k += m[k] & 0x80u ? 1u : m[k] == 0x19 ? 4u : 2u + m[k + 1u];
    }
    memcpy(a + o, id, sizeof id);
    hang_up();
    signal(a, o + sizeof id);
    mlog("network: the phone attaches for packet data");
}

// IPCP: yes to the address and the name servers, no to all else. The answers' length
static uint32_t ipcp(const uint8_t *c, uint32_t len, uint8_t *a)
{
    static const uint8_t phone[4] = { N6230I_NET_PHONE }, dns[4] = { N6230I_NET_DNS };
    uint32_t o = 0;

    for (int refuse = 0; refuse < 2; refuse++) {
        uint8_t *h = a + o;
        uint32_t p = 7;

        for (uint32_t i = 4; i + 2u <= len && c[i + 1u] >= 2u && i + c[i + 1u] <= len; i += c[i + 1u]) {
            int known = (c[i] == 3 || c[i] == 0x81 || c[i] == 0x83) && c[i + 1u] == 6;

            if (known == refuse)
                continue;
            memcpy(h + p, c + i, c[i + 1u]);
            if (known)
                memcpy(h + p + 2u, c[i] == 3 ? phone : dns, 4);
            p += c[i + 1u];
        }
        if (p == 7u)
            continue;
        h[0] = 0x80;
        h[1] = 0x21;
        h[2] = (uint8_t)(p - 3u);
        h[3] = refuse ? 4 : 3;
        h[4] = c[1];
        h[5] = 0;
        h[6] = h[2];
        o += p;
    }
    return o;
}

static uint32_t options(const uint8_t *q, uint32_t n, uint8_t *a)   // the answer to its PPP options (24.008 10.5.6.3)
{
    uint32_t k = 1, o = 1;

    if (!n || q[0] & 7u)
        return 0;
    a[0] = 0x80;
    while (k + 7u <= n) {
        uint32_t what = (uint32_t)q[k] << 8 | q[k + 1u], len = q[k + 2u];
        const uint8_t *c = q + k + 3u;

        k += 3u + len;
        if (len < 4u || k > n)
            break;
        if (o + 11u + len > 60u)
            continue;
        if (what == 0xC023 && c[0] == 1) {              // PAP: any name will do
            const uint8_t yes[] = { 0xC0, 0x23, 5, 2, c[1], 0, 5, 0 };
            memcpy(a + o, yes, sizeof yes);
            o += sizeof yes;
        } else if (what == 0xC223 && c[0] == 2) {       // CHAP too
            const uint8_t yes[] = { 0xC2, 0x23, 4, 3, c[1], 0, 4 };
            memcpy(a + o, yes, sizeof yes);
            o += sizeof yes;
        } else if (what == 0x8021 && c[0] == 1) {
            o += ipcp(c, len, a + o);
        }
    }
    return o > 1u ? o : 0;
}

static void connect(const uint8_t *m, uint32_t n)
{
    uint8_t a[96] = { (uint8_t)(0x80u | m[0]), 0x42 };
    static const uint8_t address[] = { 0x04, 0x2B, 6, 0x01, 0x21, N6230I_NET_PHONE };    // radio priority 4
    static const uint8_t quality[] = { 0x23, 0x42, 0x1F };                              // best effort
    uint32_t k = 4, o, nsapi = m[2] & 15u, more = 0;

    if (n < 6u || (s.open && (nsapi != s.nsapi || (m[0] >> 4 & 7u) != s.ti))) {
        a[1] = 0x43;
        a[2] = 26;                          // one connection only
        signal(a, 3);
        return;
    }
    if (!s.open) {
        s.nup = s.ndown = s.npdu = 0;
        s.up_seg = 0;
        NET->down_r = NET->down_w;
        NET->session++;
        mlog("network: a data connection is open");
    }
    s.open = 1;
    s.ti = m[0] >> 4 & 7u;
    s.nsapi = (uint8_t)nsapi;
    s.sapi = m[3] & 15u;
    if (s.sapi != 3u && s.sapi != 5u && s.sapi != 9u && s.sapi != 11u)
        s.sapi = 3;
    a[2] = s.sapi;
    a[3] = sizeof quality;
    memcpy(a + 4, quality, sizeof quality);
    o = 4u + sizeof quality;
    memcpy(a + o, address, sizeof address);
    o += sizeof address;
    k += 1u + m[k];                         // its quality, its address
    if (k < n)
        k += 1u + m[k];
    while (k + 1u < n && !more) {
        if (m[k] == 0x27 && k + 2u + m[k + 1u] <= n) {
            more = options(m + k + 2u, m[k + 1u], a + o + 2u);
            if (more) {
                a[o] = 0x27;
                a[o + 1u] = (uint8_t)more;
                o += 2u + more;
            }
        }
        k += m[k] & 0x80u ? 1u : 2u + m[k + 1u];
    }
    signal(a, o);
}

// 24.008's protocols and messages
enum { P_MOBILITY = 8, P_SESSION = 10 };
enum { ATTACH = 0x01, ATTACHED = 0x03, DETACH = 0x05, AREA_UPDATE = 0x08 };
enum { ACTIVATE = 0x41, DEACTIVATE = 0x46, DEACTIVATED = 0x47, MODIFY = 0x4A, MODIFIED = 0x4B, STATUS = 0x55 };
#define NOT_IMPLEMENTED 97

static void signalling(const uint8_t *m, uint32_t n)
{
    static const uint8_t detached[] = { 0x08, 0x06, 0x00 }, moved[] = { 0x08, 0x09, 0x00, 0x49, AREA };
    uint8_t a[3] = { (uint8_t)(0x80u | m[0]) };

    if (n < 2u)
        return;
    if ((m[0] & 15u) == P_MOBILITY) {
        if (m[1] == ATTACH && n > 6u) {
            attach(m, n);
        } else if (m[1] == ATTACHED) {      // from here on by its new name
            s.tlli = PTMSI;
        } else if (m[1] == DETACH && n > 2u) {
            hang_up();
            if (!(m[2] & 8u))               // not at switching off
                signal(detached, sizeof detached);
        } else if (m[1] == AREA_UPDATE) {
            signal(moved, sizeof moved);
        }
    } else if ((m[0] & 15u) == P_SESSION) {
        if (m[1] == ACTIVATE && n > 4u) {
            connect(m, n);
        } else if (m[1] == DEACTIVATE) {
            if (s.open && s.ti == (m[0] >> 4 & 7u))
                hang_up();
            a[1] = DEACTIVATED;
            signal(a, 2);
        } else if (m[1] == MODIFY) {        // other terms: these stay
            a[1] = MODIFIED;
            signal(a, 2);
        } else if (m[1] != STATUS) {
            a[1] = STATUS;
            a[2] = NOT_IMPLEMENTED;
            signal(a, 3);
        }
    }
}

static void packet_up(uint32_t sapi, const uint8_t *p, uint32_t n)      // a piece of a packet from the phone
{
    uint32_t first = n && p[0] & 0x40u, k = first ? 4u : 3u, seg;

    if (n <= k || !(p[0] & 0x20u) || !s.open || (p[0] & 15u) != s.nsapi || sapi != s.sapi || (first && p[1]))
        return;
    seg = p[k - 2u] >> 4;
    if (first)
        s.nup = s.up_seg = 0;
    if (seg != s.up_seg || (!first && !s.nup) || s.nup + n - k > N6230I_NET_MTU) {
        s.nup = 0;
        return;
    }
    s.up_seg = (s.up_seg + 1u) & 15u;
    memcpy(s.up_pkt + s.nup, p + k, n - k);
    s.nup += n - k;
    if (p[0] & 0x10u)
        return;
    if (NET->up_w - NET->up_r < PL_NET_SLOTS) {             // else lost, as on any network
        copy_out(NET->up_w % PL_NET_SLOTS, s.up_pkt, s.nup);
        __sync_synchronize();
        NET->up_w++;
    }
    s.nup = 0;
}

static void frame_up(void)
{
    const uint8_t *f = s.frame;
    uint32_t n = s.nframe, c;

    s.nframe = 0;
    if (n < 7u || (f[1] & 0xE0u) != 0xC0u || f[2] & 2u)     // not unacknowledged information in the clear
        return;
    c = check(f, n - 3u);
    if (f[n - 3u] != (c & 255u) || f[n - 2u] != (c >> 8 & 255u) || f[n - 1u] != c >> 16) {
        mlog("network: a damaged frame from the phone");
        return;
    }
    if ((f[0] & 15u) == 1u)
        signalling(f + 3, n - 6u);
    else
        packet_up(f[0] & 15u, f + 3, n - 6u);
}

static int packet_waits(void) { return s.open && (s.ndown || NET->down_w != NET->down_r); }
static int to_send(void) { return s.nout || s.nqueue || packet_waits(); }

static void frame_next(void)            // the next frame to the phone: signalling first, then packets piece by piece
{
    uint32_t head, n;

    if (s.nqueue) {
        memcpy(s.out + 3, s.queue[0], s.len[0]);
        n = s.len[0];
        s.nqueue--;
        for (uint32_t i = 0; i < s.nqueue; i++) {
            memcpy(s.queue[i], s.queue[i + 1u], s.len[i + 1u]);
            s.len[i] = s.len[i + 1u];
        }
        frame_down(1, n);
        return;
    }
    if (!packet_waits())
        return;
    if (!s.ndown) {
        volatile uint32_t *from = g_net + (PL_NET_DOWN - PL_NET_BASE + NET->down_r % PL_NET_SLOTS * PL_NET_SLOT) / 4u;

        __sync_synchronize();
        n = *from++;
        n = n > N6230I_NET_MTU ? N6230I_NET_MTU : n;
        for (uint32_t i = 0; i < n; i += 4u) {
            uint32_t v = *from++;

            for (uint32_t k = 0; k < 4u; k++)
                s.down_pkt[i + k] = (uint8_t)(v >> 8u * k);
        }
        __sync_synchronize();
        NET->down_r++;
        if (!n)
            return;
        s.ndown = n;
        s.down_at = s.down_seg = 0;
        s.npdu = (s.npdu + 1u) & 4095u;
    }
    head = s.down_at ? 3u : 4u;
    n = s.ndown - s.down_at;
    n = n > SEGMENT - head ? SEGMENT - head : n;
    s.out[3] = (uint8_t)(0x20u | (s.down_at ? 0u : 0x40u) | (s.down_at + n < s.ndown ? 0x10u : 0u) | s.nsapi);
    s.out[4] = 0;
    s.out[1u + head] = (uint8_t)(s.down_seg++ << 4 | s.npdu >> 8);
    s.out[2u + head] = (uint8_t)s.npdu;
    memcpy(s.out + 3u + head, s.down_pkt + s.down_at, n);
    s.down_at += n;
    if (s.down_at == s.ndown)
        s.ndown = 0;
    frame_down(s.sapi, head + n);
}

// ---- blocks from the phone

static void piece(const uint8_t *p, uint32_t n)
{
    if (s.nframe + n > FRAME_MAX)
        s.nframe = 0;
    memcpy(s.frame + s.nframe, p, n);
    s.nframe += n;
}

static void data_up(const uint8_t *b)
{
    uint32_t k = 3, li = 3, more = 1;

    if (!s.up || (b[1] >> 1 & 31u) != UP_FLOW)
        return;
    s.up_turns = 0;
    s.up_heard = g_now;
    s.up_unacked++;
    if (b[2] >> 1 != s.up_next)             // sent again before it had our word
        return;
    s.up_next = (s.up_next + 1u) & 127u;
    if (!(b[2] & 1u))
        while (!(b[k++] & 1u) && k < BLOCK - 1u)
            ;
    if (b[1] & 1u && k + 4u <= BLOCK) {
        s.tlli = be32(b + k);
        s.have_tlli = 1;
        k += 4;
    }
    if (b[1] & 0x40u)
        k++;
    if (!(b[2] & 1u)) {                     // ends of frames
        for (; more && li < BLOCK && k <= BLOCK; li++) {
            uint32_t n = b[li] >> 2;

            if (!n)                         // the frame's last octet did not fit beside its length
                break;
            if (n > BLOCK - k)
                n = BLOCK - k;
            piece(b + k, n);
            frame_up();
            k += n;
            if (!(b[li] & 2u))
                k = BLOCK;
            more = !(b[li] & 1u);
        }
    }
    if (k < BLOCK)
        piece(b + k, BLOCK - k);
    if (!(b[0] >> 2 & 15u)) {               // the last block
        if (s.nframe)
            frame_up();
        s.up_last = 1;
    }
}

static void down_close(void)
{
    s.down = 0;
    s.down_ended = g_now;
}

static void ack_down(const uint8_t *b)      // what the phone has of our flow
{
    uint32_t at = 14, final, ssn;

    if (get(b, &at, 5) != DOWN_FLOW || !s.down)
        return;
    final = get(b, &at, 1);
    ssn = get(b, &at, 7);
    s.down_heard = g_now;
    s.polled = s.tries = 0;
    for (uint32_t i = 0; i < 64u; i++) {
        uint32_t n = (ssn + 64u + i) & 127u, have = get(b, &at, 1);

        if (((n - s.va) & 127u) < ((s.vs - s.va) & 127u) && s.state[n])
            s.state[n] = have ? 0 : MISSING;
    }
    while (s.va != s.vs && !s.state[s.va])
        s.va = (s.va + 1u) & 127u;
    if (get(b, &at, 1) && !s.want && !s.up && g_now > s.up_ended + SETTLE) {
        s.want = 2;
        s.want_down = 1;
    }
    if (final)
        down_close();
}

void gprs_up(const uint8_t *b)
{
    uint32_t at = 14;

    if (b[0] >> 6 == 0) {
        data_up(b);
        return;
    }
    if (b[0] >> 6 != 1u)
        return;
    switch (b[1] >> 2) {
    case CONTROL_ACK:                       // our last word on its flow
        if (s.up && s.up_final) {
            s.up = 0;
            s.up_ended = g_now;
        }
        break;
    case ACK_DOWN:
        ack_down(b);
        break;
    case WANT_UP:
        if (get(b, &at, 1))
            at += 2;
        if (!get(b, &at, 1) || s.want)
            break;
        s.up = 0;
        s.tlli = get(b, &at, 32);
        s.want = 4;
        s.want_down = 0;
        break;
    default:
        break;
    }
}

// ---- blocks to the phone

static struct bits control(uint8_t *b, uint32_t type, int poll)
{
    struct bits w = bits(b + 1, BLOCK - 1u);

    b[0] = 0x40u | (poll ? 8u : 0u);
    add(&w, type << 2, 8);
    return w;
}

static void tell_ack(uint8_t *b, int final)
{
    struct bits w = control(b, ACK_UP, final);

    add(&w, 0, 2);
    add(&w, UP_FLOW, 5);
    add(&w, 0, 3);
    add(&w, final ? 1 : 0, 1);
    add(&w, s.up_next, 7);
    add(&w, 0xFFFFFFFFu, 32);
    add(&w, 0xFFFFFFFFu, 32);
    add(&w, s.up_known ? 0 : 1, 1);
    if (!s.up_known)
        add(&w, s.tlli, 32);
    add(&w, 0, 5);
    s.up_known = 1;
    s.up_unacked = 0;
}

static void tell_up(uint8_t *b)             // a flow for the phone to send in
{
    struct bits w = control(b, ASSIGN_UP, 0);

    if (s.want_down) {
        add(&w, 1, 3);
        add(&w, DOWN_FLOW, 5);
    } else {
        add(&w, 2, 3);
        add(&w, s.tlli, 32);
    }
    add(&w, 0, 4);
    add(&w, 0x80, 8);                       // no timing advance
    add(&w, 0, 1);
    add(&w, 1, 2);
    add(&w, 0, 3);
    add(&w, 1, 1);
    add(&w, UP_FLOW, 5);
    add(&w, 0, 3);
    for (uint32_t t = 0; t < 8u; t++)
        add(&w, t == TN ? 8u | TURN : 0u, t == TN ? 4 : 1);
    add(&w, 0, 1);
    up_open(1);
}

static void release_up(uint8_t *b)          // the phone leaves the channel and asks for another flow
{
    struct bits w = control(b, RELEASE, 0);

    add(&w, 0, 2);
    add(&w, UP_FLOW, 5);
    add(&w, 2, 2);
    add(&w, 2, 4);                          // abnormal: a normal one waits for the data that does not come
    s.up = 0;
    s.up_ended = g_now;
}

static void tell_down(uint8_t *b)           // a flow for the phone to listen to
{
    struct bits w = control(b, ASSIGN_DOWN, 0);

    add(&w, 0, 3);
    add(&w, UP_FLOW, 5);
    add(&w, 0, 4);
    add(&w, g_now < s.down_ended + GUARD, 1);   // a new flow, though the phone still minds the last one's number
    add(&w, 0x80u >> TN, 8);
    add(&w, 0x80, 8);
    add(&w, 1, 3);
    add(&w, DOWN_FLOW, 5);
    add(&w, 0, 4);
    down_open();
}

static void data_block(uint8_t *b, uint32_t n, int poll)
{
    b[0] = poll ? 8 : 0;
    memcpy(b + 1, s.sent[n], BLOCK - 1u);
    s.state[n] = WAITING;
    s.since_poll = poll ? 0 : s.since_poll + 1u;
    if (poll)
        s.polled = ANSWER;
}

static void data_new(int last)              // the next numbered block: of the frame being sent, or of an empty one
{
    static const uint8_t empty[] = { 0x43, 0xC0, 0x01, 0x2B, 0x2B, 0x2B };
    uint8_t *b = s.sent[s.vs];
    const uint8_t *from = s.nout ? s.out + s.at : empty;
    uint32_t left = s.nout ? s.nout - s.at : sizeof empty, n = left;

    b[0] = (uint8_t)(DOWN_FLOW << 1 | (last ? 1u : 0u));
    b[1] = (uint8_t)(s.vs << 1 | (left > DATA ? 1u : 0u));
    if (left > DATA) {
        n = DATA;
        memcpy(b + 2, from, n);
    } else {                                // a frame of just a block's length keeps its last octet for the next
        n = left == DATA ? DATA - 1u : left;
        b[2] = (uint8_t)((left == DATA ? 0u : left << 2) | 1u);
        memcpy(b + 3, from, n);
        for (uint32_t i = 3u + n; i < BLOCK - 1u; i++)
            b[i] = 0x2B;
    }
    if (s.nout) {
        s.at += n;
        if (s.at == s.nout)
            s.nout = 0;
    }
    s.vs = (s.vs + 1u) & 127u;
}

static int data_down(uint8_t *b)            // 0: nothing now
{
    uint32_t out = (s.vs - s.va) & 127u, n;
    int poll = !s.polled && s.since_poll + 1u >= ASK_EVERY;

    if (s.polled)
        s.polled--;
    for (uint32_t i = 0; i < out; i++) {
        n = (s.va + i) & 127u;
        if (s.state[n] == MISSING) {
            data_block(b, n, poll || (s.down_last && !s.polled));
            return 1;
        }
    }
    if (s.down_last || out == WINDOW) {     // all is out: its word on it
        if (s.polled || !out)
            return 0;
        data_block(b, s.down_last ? (s.vs + 127u) & 127u : s.va, 1);
        return 1;
    }
    if (!s.nout)
        frame_next();
    if (!s.nout) {
        s.idle++;
        if (s.idle <= LINGER && s.idle % ACK_EVERY)
            return 0;
        s.down_last = s.idle > LINGER;
        poll = 1;
    } else {
        s.idle = 0;
    }
    n = s.vs;
    data_new(s.down_last);
    data_block(b, n, poll);
    return 1;
}

void gprs_down(uint8_t *b)                  // the packet channel's next block
{
    int done = 1;

    if (s.want && !--s.want) {
        tell_up(b);
    } else if (s.up && s.up_known && !s.up_last && s.up_turns > STUCK) {
        release_up(b);
    } else if (s.up && s.have_tlli && !s.up_known && (!s.up_last || (!s.down && to_send()))) {
        tell_ack(b, 0);
    } else if (s.up && s.up_known && !s.up_final && !s.down && to_send()) {
        tell_down(b);
    } else if (s.up && s.up_last && (!s.up_final || ++s.up_asked > ANSWER)) {
        s.up_asked = 0;
        if (++s.up_final > 4u)
            s.up = 0;
        tell_ack(b, 1);
    } else if (s.up && !s.up_last && s.up_unacked >= ACK_EVERY) {
        tell_ack(b, 0);
    } else {
        done = 0;
    }
    if (!done && s.down && s.down_wait)
        s.down_wait--;
    else if (!done && s.down)
        done = data_down(b);
    if (!done) {
        struct bits w = control(b, DUMMY, 0);

        add(&w, 0, 1);
    }
    if (s.up && !s.up_last) {
        b[0] |= TURN;
        s.up_turns++;
    } else {
        b[0] |= NO_TURN;
    }
}

int gprs_more(uint8_t *b)               // the phone's other three downlink slots: data only, all told as on the first
{
    uint32_t n = s.va;

    if (!s.down || s.down_wait || s.down_last || ((s.vs - s.va) & 127u) >= WINDOW)
        return 0;
    while (n != s.vs && s.state[n] != MISSING)
        n = (n + 1u) & 127u;
    if ((n == s.vs && !to_send()) || !data_down(b))
        return 0;
    b[0] |= NO_TURN;
    return 1;
}

void gprs_run(void)                         // every frame: flows the phone has left
{
    if (s.up && g_now > s.up_heard + SILENT)
        s.up = 0;
    if (s.down && g_now > s.down_heard + UNHEARD) {
        down_close();
        s.at = 0;                           // the frame goes whole on the next
    }
}

void gprs_reset(void)
{
    hang_up();
    memset(&s, 0, sizeof s);
}
