// SPDX-License-Identifier: GPL-3.0-or-later
// The 6230i's hardware as the phone's code sees it: device registers (dev.c, power.c, flash.c, lcd.c), the two
// DSPs' side of their mailboxes (dsp.c and the files it uses), the SIM reader with its card (sim.c) and the memory
// card's port (mmc.c). Nothing here knows about the A9, so the same files also run on a PC.
#ifndef N6230I_DEV_H
#define N6230I_DEV_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define HZ          26000000u           // time is counted in ticks of the phone's 26 MHz system clock
#define NEVER       (1ull << 62)

static inline uint64_t least(uint64_t a, uint64_t b) { return a < b ? a : b; }
static inline uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static inline uint32_t be32(const uint8_t *p) { return be16(p) << 16 | be16(p + 2); }
static inline uint32_t le32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

enum { LINE_IRQ = 1, LINE_FIQ = 2 };
enum { STOP_NONE, STOP_OFF, STOP_RESET };

extern uint64_t g_now;                  // the time; the caller moves it before any call here

void     dev_init(uint32_t clock, uint32_t clock_regs);     // power on; the clock chip's state (n6230i_status.h)
int      dev_is(uint32_t pa);           // a register (or the OneNAND), not memory
uint32_t dev_read(uint32_t pa, unsigned size);
void     dev_write(uint32_t pa, unsigned size, uint32_t v);
void     dev_run(void);                 // everything that is due by g_now
void     dev_moved(void);               // a device's next event is nearer now
uint64_t dev_next(void);                // when dev_run has something to do next
unsigned dev_lines(void);               // LINE_*: the CPU's interrupt inputs
int      dev_sleeping(void);            // the phone stopped its CPU clock: 1 once, until an interrupt line is up
unsigned dev_stopped(void);             // STOP_*: the phone switched itself off or asked for a reset
void     dev_keys(uint32_t keys);       // the keys held now (N6230IK_* bits)

// the screen: RGB565
#define LCD_SIDE 208u
extern uint16_t g_lcd[LCD_SIDE * LCD_SIDE];
extern uint32_t g_lcd_changes;          // counts writes to it, and switching it on or off
extern uint64_t g_lcd_at;               // when the last one was
int      lcd_line(uint32_t y);          // 0: line y is blank
int      lcd_lit(void);
void     lcd_touch(void);
uint32_t uem_light(void);               // 0 off to 0xFF
uint32_t uem_vibra(void);               // the same

extern uint32_t g_nor_gen, g_nand_gen, g_sim_gen;       // count changes to the flashes and the SIM

// ---- what the surroundings provide (guest.c, or a test on a PC)
extern uint8_t *g_nor, *g_nand, *g_sim, *g_regs;        // PL_NOR_SIZE, PL_NAND_SIZE, PL_SIM_SIZE and PL_REGS_SIZE bytes
extern volatile uint8_t *g_nand_dirty;                  // PL_NAND_DIRTY
extern uint8_t g_nand_window[];                         // flash.c
uint8_t *plat_ram(uint32_t pa, uint32_t n);     // the phone's memory at pa, or NULL
void     plat_flash_changed(void *p, uint32_t n);       // p is flash that Linux will read
void     mlog(const char *fmt, ...);            // %x %u %d %c %s

// ---- between these files

// dev.c
#define NAND_PA     0x02000000u
#define NAND_WINDOW 0x20000u            // the OneNAND's addresses
void ctsi_raise(unsigned bank, unsigned bit);
void ctsi_level(unsigned bank, unsigned bit, int on);
int  ctsi_masked(unsigned bank, unsigned bit);
void icv_raise(unsigned bank, unsigned bit);
void dev_stop(unsigned why, const char *text);          // STOP_*
uint32_t sdma_reg(unsigned ch, uint32_t off);
uint32_t sdma_pa(uint32_t at);          // the MCU's address of the DMA's
void sdma_done(unsigned ch, uint32_t pointer, uint32_t at);     // moved: its pointer's new value

// power.c
void     uem_init(uint32_t clock, uint32_t clock_regs);
uint32_t uem_reg(unsigned n);
uint32_t uem_clock(void);
uint32_t uem_clock_regs(void);
void     uem_line(void);                // its interrupt, worked out again
void     uem_run(void);
uint64_t uem_next(void);
uint32_t cbus_read(unsigned dev, unsigned reg);
void     cbus_write(unsigned dev, unsigned reg, uint32_t v);
void     power_key(int down);

// flash.c
void     flash_init(void);
void     flash_run(void);
uint64_t flash_next(void);
void     flash_settle(void);            // before the phone's memory is saved for good
uint32_t nand_read(uint32_t off, unsigned size);
void     nand_write(uint32_t off, unsigned size, uint32_t v);
void     nor_write(uint32_t pa, uint32_t v);

// lcd.c
void     lcd_init(void);
uint32_t dif_read(uint32_t off, unsigned size);
void     dif_write(uint32_t off, unsigned size, uint32_t v);
void     dif_dma(const uint32_t *p, uint32_t n);        // n words from the system DMA

// snd.c: all the sound DSP plays put together
void     plat_audio(const int16_t *frames, uint32_t n);         // n stereo frames, 48 kHz
void     snd_reset(void);
void     snd_run(void);
uint64_t snd_next(void);
void     snd_wake(void);                                        // there is something to play

// tone.c: the sound DSP's tones
void     tone_ask(const uint8_t *r, uint32_t n);                // an F3/00 request
int      tone_step(int32_t (*mix)[2], uint32_t frames);         // 5 ms; 1: a tone sounds or waits
void     tone_reset(void);

// music.c: the sound DSP's music player
extern volatile uint32_t *g_dec;        // PL_DEC_BASE, PL_DEC_SIZE bytes; video.c uses it too
void     music_start(uint32_t codec, uint32_t rate, uint32_t channels);     // N6230IDEC_*; the rest for PCM and M4A
void     music_block(uint32_t pa, uint32_t bytes, uint32_t tag, int last);
void     music_stop(uint32_t *bytes, uint32_t *tenths);         // played since the last block music_used gave
int      music_used(uint32_t *tag, uint32_t *tenths);           // 1: a block has been played, and how long it lasted
void     music_volume(uint32_t level);
int      music_step(int32_t (*mix)[2], uint32_t frames);        // 1: a stream is open
void     music_reset(void);
void     speech_start(void);                                    // a clip's sound; music_stop ends it
void     speech_frame(const uint8_t *p);                        // 32 bytes: an AMR frame, its type byte first
void     speech_play(int on);
int      speech_room(void);                     // 1: more can come: less than 160 ms are waiting, or it is not playing

// video.c: the sound DSP's video player
void     video_start(uint32_t codec, uint32_t w, uint32_t h);                           // N6230IVID_*
void     video_block(const uint8_t *p);                         // N6230IVID_BLOCK bytes
int      video_room(void);                                      // 1: it can take a block
void     video_paused(void);                                    // the clip is, now
struct picture { uint32_t number, w, h; int last; };
int      video_picture(uint32_t pa, struct picture *p);     // the next one to pa. 0: not yet, -1: there will be none
void     video_contrast(uint32_t level);
void     video_stop(void);

// dsp.c: the two DSPs
void dsp_init(void);
void dsp_hold(unsigned k, int held);
void dsp_run(void);
uint64_t dsp_next(void);
// a message of the radio's
void dsp_radio(uint32_t res, uint32_t to, uint32_t from, uint32_t msg, const uint8_t *b, uint32_t n);

// net.c: the radio's layer 1 and the network behind it
enum { NET_SEND = 1, NET_SENT };        // as N6230ISET_*
extern uint32_t g_net_settings, g_net_signal;
int  net_request(const uint8_t *r, uint32_t n);             // 1: it was the radio's
void net_run(void);
void net_reset(void);

// gprs.c: the network's packet data. Blocks are 23 octets
extern volatile uint32_t *g_net;        // PL_NET_BASE: struct n6230inet and its rings
int  gprs_block_end(uint32_t f52);                          // does this frame of the 52-multiframe end a block?
void gprs_broadcast(uint8_t *b);                            // system information 13
int  gprs_access(uint32_t f, uint32_t ref, uint8_t *b);     // 1: a packet access burst, and `b` its answer
int  gprs_page(uint32_t f, uint8_t *b);                     // 1: the phone's paging block carries `b`
void gprs_up(const uint8_t *b);
void gprs_down(uint8_t *b);
int  gprs_more(uint8_t *b);                                 // 1: another block of data at the same time
void gprs_run(void);
void gprs_reset(void);

// mmc.c: the memory card's port
uint32_t plat_card(void);               // the card's 512-byte sectors, 0: no card
// moves a sector to p, or from p for a write. 1: done; 0: under way, ask again with first 0; -1: failed
int  plat_card_io(int write, uint32_t sector, uint8_t *p, int first);
void mmc_init(void);
uint32_t mmc_read(uint32_t off, unsigned size);
void mmc_write(uint32_t off);                   // after the register was stored
void mmc_moves(void);                           // a channel was started
void mmc_run(void);
uint64_t mmc_next(void);

// sim.c: the SIM reader and its card
void sim_init(void);
uint32_t sim_read(uint32_t off);
void sim_write(uint32_t off, uint32_t v);
uint32_t sim_status(void);
void sim_run(void);
uint64_t sim_next(void);

#endif
