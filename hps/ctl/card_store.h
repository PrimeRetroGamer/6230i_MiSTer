// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef N6230I_CARD_STORE_H
#define N6230I_CARD_STORE_H

#include <stdint.h>

// A card (n6230i_card.h) built from a host folder. File contents are read from the folder's files; the phone's writes
// go to a journal in the folder (.n6230i-storage) and are written back into the folder by card_commit.
struct card_store;

// Opens the folder as a card. Writes a previous session left in the journal are written back first.
struct card_store *card_open(const char *folder);
void card_close(struct card_store *card);
int card_read(struct card_store *card, uint32_t lba, uint32_t count, void *data);
int card_write(struct card_store *card, uint32_t lba, uint32_t count, const void *data);
// The phone's file updates are complete up to here (it went quiet, or it has stopped).
int card_mark(struct card_store *card);
// Writes the journal up to its last mark back into the folder. Afterwards the store no longer matches the folder:
// close it and open the folder again.
int card_commit(struct card_store *card);
// Entries the last write-back left out: names the folder can't hold (a line in the log each)
unsigned card_left_out(const struct card_store *card);
// Just after card_open: the last session's changes are still only in the journal; the errno of their write-back
int card_unsaved(const struct card_store *card);
#endif
