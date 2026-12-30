// SPDX-License-Identifier: GPL-3.0-or-later
// n6230ictl's own files share this.
#ifndef N6230I_CTL_H
#define N6230I_CTL_H

#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "java.h"
#include "../common/n6230i_files.h"
#include "../common/n6230i_platform.h"
#include "../common/n6230i_status.h"

#define CORE        "6230i"
#define GAMES       "/media/fat/games/6230i"
#define F_MON       GAMES "/bin/n6230imon.bin"
#define F_DEC       GAMES "/bin/n6230idec"
#define F_NET       GAMES "/bin/n6230inet"
#define F_FAULT     GAMES "/fault.log"
// These are in the phone's folder (folder.c)
#define FW_DIR      "firmware"
#define F_NOR       FW_DIR "/nor.bin"
#define F_PACK      FW_DIR "/pack.bin"
#define F_CONTENT   FW_DIR "/content.bin"
#define F_CARD      "memcard"
#define SAVES       "/media/fat/saves/6230i"
#define F_NEW       SAVES "/new-gallery"        // while there: the phone still has to unpack content.bin
#define F_SETTINGS  SAVES "/settings.txt"       // there once the phone was sent the Internet settings
#define F_CLOCK     SAVES "/clock.txt"  // the phone's clock: its count, its registers, and the MiSTer's time then

#define ST(f)       (PL_STATUS_BASE + (uint32_t)offsetof(struct n6230ist, f))

// osd.c
uint64_t mono_ms(void);
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));       // to the log
void put_file(const char *path, const char *text);
void osd(const char *kind, const char *text);

// mem.c
extern uint8_t *g_win;                  // the phone's window, from MON_WIN_PA to PL_WIN_END
int mem_open(void);
uint32_t mrd(uint32_t pa);
int mwr(uint32_t pa, uint32_t v);
void ddr_read(void *d, uint32_t pa, uint32_t n);
void ddr_write(uint32_t pa, const void *s, uint32_t n);
void ddr_fill(uint32_t pa, uint32_t n, uint32_t v);

// cpu1.c: core 1 between Linux and the monitor
enum {
    CPU1_OK = 0, CPU1_E_LIVE = -1, CPU1_E_AFFINITY = -2, CPU1_E_SYSFS = -3, CPU1_E_REG = -4, CPU1_E_READBACK = -5,
    CPU1_E_ONLINE = -6, CPU1_E_NO_PARK_ACK = -7
};
const char *cpu1_error(int e);
const char *cpu1_state(void);           // "linux", "offline", "held" (in reset) or "unknown"
int cpu1_take(uint32_t entry);          // for the monitor at `entry`
int cpu1_recover(void);                 // parks the monitor and gives the core back
int mon_live(void);                     // its heartbeat moves; takes 100 ms

// folder.c
void enter_folder(void);

// replace.c
int replace_file(const char *tmp, const char *path);
int replace_finish(const char *path);
int set_aside(const char *path);

// save.c
extern uint8_t g_buf[PL_NOR_SIZE];      // for one file at a time
extern uint64_t g_gallery;
enum { FILE_READ, FILE_NONE, FILE_DAMAGED };       // read_whole; -1: the card can't be read
int read_whole(const char *path, uint32_t n);
int flash_load(int *new_phone);
void flash_all_changed(void);
void autosave(void);
int save_all(void);
void clock_load(void);
void clock_read(void);
void settings_load(int new_phone);
void settings_check(int stopped);
void gallery_check(int stopped);

// session.c
extern struct java g_java;
extern int g_lock;
int cpu1_with_linux(void);
int phone_start(void);
int phone_stop(void);
void helpers_check(void);
void card_halted(void);
void card_stop(int clean);

// watch.c
extern volatile sig_atomic_t g_stop;    // a signal asked the controller to stop
int cmd_watch(void);

// n6230ictl.c
void log_print(FILE *f, uint32_t want, int follow);

// keys.c
void catch_stop(void);
int cmd_press(int argc, char **argv);
int cmd_record(const char *file, unsigned seconds);
int cmd_replay(const char *file);

// debug.c
int cmd_fpga(void);
int cmd_peek(uint32_t pa, uint32_t n);
int cmd_dump(uint32_t pa, uint32_t len, const char *path);
int cmd_shot(const char *path, unsigned scale);

#endif
