// SPDX-License-Identifier: GPL-3.0-or-later
// The phone's packet data, between the monitor (hps/mon/gprs.c) and Linux (hps/net/n6230inet.c): two rings of IPv4
// packets. Each counter has one writer and only counts up; a slot is its number modulo PL_NET_SLOTS: the length, then
// the packet.
#ifndef N6230I_NET_H
#define N6230I_NET_H
#include <stdint.h>
#include "n6230i_platform.h"

#define N6230I_NET_MTU   1500u
#define N6230I_NET_PHONE 10, 0, 2, 15        // libslirp's own network
#define N6230I_NET_DNS   10, 0, 2, 3

struct n6230inet {
    uint32_t session;               // monitor: up by one when the connection opens and when it closes; odd while open
    uint32_t up_w, up_r;                    // from the phone: written by the monitor, taken by Linux
    uint32_t down_w, down_r;                // to the phone: written by Linux, taken by the monitor
};
#endif
