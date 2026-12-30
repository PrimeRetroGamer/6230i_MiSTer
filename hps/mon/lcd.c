// SPDX-License-Identifier: GPL-3.0-or-later
// The display module and its port. One command set for the Seiko and Sharp modules.
#include "regs.h"

enum { SLEEP_IN = 0x10, SLEEP_OUT, PART_ON, PART_OFF, DISPLAY_OFF = 0x28, DISPLAY_ON, SET_COLUMNS, SET_ROWS, PIXELS,
       SET_PART = 0x30, READ_ID = 0xDA };
#define MODULE_ID   0x29u
#define DIF_FIFO    8u                  // the port's registers
#define DIF_STATUS  4u

uint16_t g_lcd[LCD_SIDE * LCD_SIDE] __attribute__((aligned(4)));
uint32_t g_lcd_changes;
uint64_t g_lcd_at;

static struct {
    uint32_t op, args, x, y, x0, x1, y0, y1;
    uint8_t arg[4];                     // a range: first and last, two bytes each, the high one first
    int hi, on, awake, out;             // hi: the first byte of a pixel, or -1; out: bytes read so far
    uint32_t part, top, bottom;         // only these lines are shown (the screen saver); the rest is blank
    uint32_t setup, left;               // the port: bytes left of this chunk
} g_ls;

int lcd_lit(void) { return g_ls.on && g_ls.awake; }

int lcd_line(uint32_t y)
{
    return !g_ls.part || (g_ls.top <= g_ls.bottom ? y >= g_ls.top && y <= g_ls.bottom :
                                                    y >= g_ls.top || y <= g_ls.bottom);
}

void lcd_touch(void)                    // what is on the screen looks different now
{
    g_lcd_changes++;
    g_lcd_at = g_now;
}

static void lcd_write(int data, uint32_t b)
{
    uint32_t n, first, last;

    if (!data) {
        g_ls.op = b;
        g_ls.args = 0;
        g_ls.hi = -1;
        g_ls.out = 0;
        if (b == DISPLAY_OFF || b == DISPLAY_ON) {
            g_ls.on = b == DISPLAY_ON;
            lcd_touch();
        } else if (b == SLEEP_IN || b == SLEEP_OUT) {
            g_ls.awake = b == SLEEP_OUT;
            lcd_touch();
        } else if (b == PART_ON || b == PART_OFF) {
            g_ls.part = b == PART_ON;
            lcd_touch();
        } else if (b == PIXELS) {
            g_ls.x = g_ls.x0;
            g_ls.y = g_ls.y0;
        }
        return;
    }
    if (g_ls.op == PIXELS) {
        if (g_ls.hi < 0) {
            g_ls.hi = (int)b;
            return;
        }
        if (g_ls.x < LCD_SIDE && g_ls.y < LCD_SIDE)
            g_lcd[g_ls.y * LCD_SIDE + g_ls.x] = (uint16_t)((uint32_t)g_ls.hi << 8 | b);
        g_ls.hi = -1;
        if (++g_ls.x > g_ls.x1) {
            g_ls.x = g_ls.x0;
            if (++g_ls.y > g_ls.y1)
                g_ls.y = g_ls.y0;
        }
        return;
    }
    n = g_ls.args++;
    if (n < 4)
        g_ls.arg[n] = (uint8_t)b;
    if (n != 3)
        return;
    first = (uint32_t)g_ls.arg[0] << 8 | g_ls.arg[1];
    last = (uint32_t)g_ls.arg[2] << 8 | g_ls.arg[3];
    if (g_ls.op == SET_COLUMNS) {
        g_ls.x0 = first;
        g_ls.x1 = last;
    } else if (g_ls.op == SET_ROWS) {
        g_ls.y0 = first;
        g_ls.y1 = last;
    } else if (g_ls.op == SET_PART) {
        g_ls.top = first;
        g_ls.bottom = last;
        lcd_touch();
    }
}

// an answer comes after one dummy byte
static uint32_t lcd_read(void) { return g_ls.out++ == 1 && g_ls.op == READ_ID ? MODULE_ID : 0u; }

// INIT1: bits 0-17 the chunk's byte count less one, bit 18 data (else a command). A FIFO word carries up to four bytes,
// the low one first.
static void dif_fifo(uint32_t v)
{
    uint32_t s = get32(R_DIF), n;

    if (g_ls.left == 0 || s != g_ls.setup) {
        g_ls.setup = s;
        g_ls.left = (s & 0x3FFFFu) + 1u;
    }
    n = g_ls.left < 4u ? g_ls.left : 4u;
    g_ls.left -= n;
    for (; n; n--, v >>= 8)
        lcd_write(s >> 18 & 1u, v & 0xFFu);
}

uint32_t dif_read(uint32_t off, unsigned size)
{
    if (off == DIF_FIFO) {
        g_ls.left = 0;
        return lcd_read();
    }
    return rd(g_regs + R_DIF + off, size) | (off == DIF_STATUS ? 4u : 0u);       // bit 2: the FIFO is empty
}

void dif_write(uint32_t off, unsigned size, uint32_t v)
{
    if (off != DIF_FIFO) {
        wr(g_regs + R_DIF + off, size, v);
        return;
    }
    dif_fifo(v);
    lcd_touch();
}

void dif_dma(const uint32_t *p, uint32_t n)
{
    for (; n; n--)
        dif_fifo(*p++);
    lcd_touch();
}

void lcd_init(void)
{
    memset(&g_ls, 0, sizeof g_ls);
    memset(g_lcd, 0, sizeof g_lcd);
    g_ls.x1 = g_ls.y1 = LCD_SIDE - 1u;
    g_ls.hi = -1;
    g_lcd_changes = 1;
    g_lcd_at = 0;
}
