// SPDX-License-Identifier: GPL-3.0-or-later
// n6230inet: carries the phone's IPv4 packets (n6230i_net.h) to the Internet over the MiSTer's own connection, with
// libslirp: no interface, route or firewall rule on the MiSTer changes. n6230ictl starts and ends it with the phone.
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <time.h>
#include <unistd.h>
#include "libslirp.h"
#include "../common/n6230i_net.h"

// libslirp speaks Ethernet; the phone does not
static const uint8_t PHONE_MAC[6] = { 0x52, 0x54, 0, 0x62, 0x30, 0x15 }, ROUTER_MAC[6] = { 0x52, 0x55, 10, 0, 2, 2 };
static const uint8_t PHONE[4] = { N6230I_NET_PHONE }, ROUTER[4] = { 10, 0, 2, 2 };

static volatile uint8_t *g_mem;             // from PL_NET_BASE
static struct pollfd g_fds[256];
static unsigned g_nfds;

#define NET         ((volatile struct n6230inet *)g_mem)

static volatile uint32_t *slot(uint32_t ring, uint32_t n)
{
    return (volatile uint32_t *)(g_mem + (ring - PL_NET_BASE) + n % PL_NET_SLOTS * PL_NET_SLOT);
}

static int is_ipv4(const uint8_t *p, size_t n)
{
    unsigned head = (p[0] & 15u) * 4u;

    return n >= 20u && p[0] >> 4 == 4 && head >= 20u && head <= n && (size_t)p[2] * 256u + p[3] == n;
}

static ssize_t to_phone(const void *frame, size_t len, void *opaque)
{
    const uint8_t *p = frame, *ip = p + 14;
    uint32_t n, w = NET->down_w;
    volatile uint32_t *to = slot(PL_NET_DOWN, w);

    (void)opaque;
    if (len < 34u || p[12] != 8 || p[13] != 0)
        return (ssize_t)len;
    n = (uint32_t)ip[2] << 8 | ip[3];
    if (n > len - 14u || n > N6230I_NET_MTU || !is_ipv4(ip, n) || memcmp(ip + 16, PHONE, 4) ||
        w - NET->down_r >= PL_NET_SLOTS)
        return (ssize_t)len;                // full: lost, and sent again by who sent it
    to[0] = n;
    for (uint32_t i = 0; i < n; i += 4u) {
        uint32_t v = 0;

        memcpy(&v, ip + i, n - i < 4u ? n - i : 4u);
        to[1u + i / 4u] = v;
    }
    __sync_synchronize();
    NET->down_w = w + 1u;
    return (ssize_t)len;
}

static void from_phone(Slirp *s)
{
    uint32_t w = NET->up_w, r = NET->up_r;

    __sync_synchronize();
    for (; r != w; NET->up_r = ++r) {
        volatile uint32_t *from = slot(PL_NET_UP, r);
        uint32_t f[(16u + N6230I_NET_MTU) / 4u], n = from[0];  // the packet at a word: the header is 14 octets, after 2
        uint8_t *eth = (uint8_t *)f + 2;

        if (n > N6230I_NET_MTU)
            continue;
        for (uint32_t i = 0; i < n; i += 4u)
            f[4u + i / 4u] = from[1u + i / 4u];
        memcpy(eth, ROUTER_MAC, 6);
        memcpy(eth + 6, PHONE_MAC, 6);
        eth[12] = 8;
        eth[13] = 0;
        if (is_ipv4(eth + 14, n) && !memcmp(eth + 26, PHONE, 4))
            slirp_input(s, eth, 14 + (int)n);
        __sync_synchronize();
    }
}

static int64_t clock_ns(void *opaque)
{
    struct timespec t;

    (void)opaque;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static void socket_changed(slirp_os_socket fd, void *opaque) { (void)fd; (void)opaque; }
static void notify(void *opaque) { (void)opaque; }
static void phone_error(const char *text, void *opaque) { (void)opaque; fprintf(stderr, "n6230inet: %s\n", text); }

static int add_poll(slirp_os_socket fd, int events, void *opaque)
{
    struct pollfd *p = &g_fds[g_nfds];

    (void)opaque;
    if (g_nfds == sizeof g_fds / sizeof g_fds[0])
        return -1;
    p->fd = fd;
    p->revents = 0;
    p->events = (short)((events & SLIRP_POLL_IN ? POLLIN : 0) | (events & SLIRP_POLL_OUT ? POLLOUT : 0) |
                        (events & SLIRP_POLL_PRI ? POLLPRI : 0));
    return (int)g_nfds++;
}

static int polled(int i, void *opaque)
{
    int e = i < 0 || (unsigned)i >= g_nfds ? 0 : g_fds[i].revents;

    (void)opaque;
    return (e & POLLIN ? SLIRP_POLL_IN : 0) | (e & POLLOUT ? SLIRP_POLL_OUT : 0) | (e & POLLPRI ? SLIRP_POLL_PRI : 0) |
           (e & (POLLERR | POLLNVAL) ? SLIRP_POLL_ERR : 0) | (e & POLLHUP ? SLIRP_POLL_HUP : 0);
}

static Slirp *session_open(void)
{
    static const SlirpCb calls = { .send_packet = to_phone, .guest_error = phone_error, .clock_get_ns = clock_ns,
                                   .register_poll_socket = socket_changed, .unregister_poll_socket = socket_changed,
                                   .notify = notify };
    const SlirpConfig c = {
        .version = SLIRP_CONFIG_VERSION_MAX,
        .in_enabled = true,
        .vnetwork.s_addr = htonl(0x0A000200u),
        .vnetmask.s_addr = htonl(0xFFFFFF00u),
        .vhost.s_addr = htonl(0x0A000202u),
        .vnameserver.s_addr = htonl(0x0A000203u),
        .vdhcp_start.s_addr = htonl(0x0A00020Fu),
        .if_mtu = N6230I_NET_MTU,
        .if_mru = N6230I_NET_MTU,
        .disable_host_loopback = true,
        .disable_dhcp = true,
    };
    uint8_t arp[42] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 8, 6, 0, 1, 8, 0, 6, 4, 0, 1 };
    Slirp *s = slirp_new(&c, &calls, NULL);

    if (!s)
        return NULL;
    memcpy(arp + 6, PHONE_MAC, 6);          // the phone's address, told once
    memcpy(arp + 22, PHONE_MAC, 6);
    memcpy(arp + 28, PHONE, 4);
    memcpy(arp + 38, ROUTER, 4);
    slirp_input(s, arp, sizeof arp);
    return s;
}

int main(void)
{
    int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
    Slirp *s = NULL;
    uint32_t session = 0;

    prctl(PR_SET_PDEATHSIG, SIGKILL);       // it ends with n6230ictl
    signal(SIGPIPE, SIG_IGN);
    g_mem = mmap(NULL, PL_NET_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, PL_NET_BASE);
    if (fd < 0 || (volatile void *)g_mem == MAP_FAILED) {
        perror("n6230inet: /dev/mem");
        return 1;
    }
    NET->up_r = NET->up_w;
    for (;;) {
        uint32_t timeout = 5;

        if (NET->session != session) {
            session = NET->session;
            if (s)
                slirp_cleanup(s);
            s = session & 1u ? session_open() : NULL;
            if (!s && session & 1u) {
                fputs("n6230inet: libslirp does not start\n", stderr);
                return 1;
            }
        }
        if (!s) {
            poll(NULL, 0, 50);
            continue;
        }
        from_phone(s);
        g_nfds = 0;
        slirp_pollfds_fill_socket(s, &timeout, add_poll, NULL);
        int r = poll(g_fds, g_nfds, timeout > 5u ? 5 : (int)timeout);
        slirp_pollfds_poll(s, r < 0 && errno != EINTR, polled, NULL);
    }
}
