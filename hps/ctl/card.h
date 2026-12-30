// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef N6230I_CARD_WORKER_H
#define N6230I_CARD_WORKER_H

#include <signal.h>

#include "../common/n6230i_card.h"

// Serves the folder dir as the phone's memory card until *stop, then writes the phone's changes back into it. *halted:
// the phone is about to be stopped. *clean at *stop: it had switched off or reset, so all its writes are complete. A
// process of its own: it answers in fractions of a millisecond. notice: osd()
void card_worker(const char *dir, volatile struct n6230icard_io *io, volatile void *buffer,
                 const volatile sig_atomic_t *stop, const volatile sig_atomic_t *halted,
                 const volatile sig_atomic_t *clean, void (*notice)(const char *kind, const char *text));

#endif
