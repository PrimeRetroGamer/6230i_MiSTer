// SPDX-License-Identifier: GPL-3.0-or-later
// n6230ictl: the 6230i core's controller under Linux. It loads the phone's flash into DDR, starts the monitor on core
// 1, saves what the phone changes, and debugs it. usage() has the commands.
//
// Files, in /media/fat: games/6230i/firmware/nor.bin, pack.bin and content.bin, made from Nokia's package files there
// (firmware.c), games/6230i/bin/n6230imon.bin, and the phone's own data in saves/6230i: flash.raw (the NOR from
// 0xC00000 up), nand.raw and sim.raw. None of those has to exist: the phone formats its memory itself, with the gallery
// from content.bin, and the monitor makes a new SIM.
// The folder games/6230i/memcard is the memory card, 1 GB at most (card.c).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "ctl.h"

static const char *const COUNTERS[N6230IT_N] = { "device", "flash", "unaligned", "cp15", "irq", "fiq", "tick",
                                                "asleep ms" };

static int usage(void)
{
    puts("n6230ictl watch                  started by MiSTer_6230i: runs the phone while the 6230i core is loaded\n"
         "n6230ictl install FILE           a Java program, as \"Install Java app\" in the OSD does (the full path)\n"
         "n6230ictl status | fpga          the monitor and core 1, the 6230i core's registers\n"
         "n6230ictl log [-f] [-n BYTES]    the monitor's log\n"
         "n6230ictl cmd [NAME [ARG]]       a monitor command; without a name lists them\n"
         "n6230ictl press KEY[:MS]...      0-9 * # up down left right ok lsk rsk send end volup voldown\n"
         "n6230ictl power [MS]             hold the power key (1500 ms)\n"
         "n6230ictl record FILE [S] | replay FILE\n"
         "n6230ictl shot [FILE.png] [SCALE]\n"
         "n6230ictl peek PA [N] | poke PA V | fill PA LEN V | dump PA LEN FILE");
    return 1;
}

static uint32_t num(const char *s) { return (uint32_t)strtoul(s, NULL, 0); }

// The monitor's log, its last `want` bytes. follow: goes on with what is added
void log_print(FILE *f, uint32_t want, int follow)
{
    uint32_t size = mrd(PL_LOG_BASE + 4), head = mrd(PL_LOG_BASE + 8);

    if (mrd(PL_LOG_BASE) != N6230ILOG_MAGIC || size != PL_LOG_SIZE - sizeof(struct n6230ilog)) {
        fputs("no log\n", f);
        return;
    }
    uint32_t cur = head > size ? head - size : 0;
    if (head - cur > want)
        cur = head - want;
    for (;;) {
        for (; cur != head; cur++) {
            uint32_t at = PL_LOG_BASE + (uint32_t)sizeof(struct n6230ilog) + cur % size;
            fputc((int)(mrd(at & ~3u) >> 8 * (at & 3u) & 0xFFu), f);
        }
        if (!follow || fflush(f))
            return;
        usleep(50000);
        head = mrd(PL_LOG_BASE + 8);
        if (head - cur > size)              // it was overwritten, or a new monitor began a new log
            cur = head > size ? head - size : 0;
    }
}

static int cmd_status(void)
{
    char ver[17] = "";
    if (mem_open() || mrd(ST(magic)) != N6230IST_MAGIC) {
        puts("no monitor");
        return 1;
    }
    for (int i = 0; i < 4; i++) {
        uint32_t w = mrd(ST(version) + 4 * (uint32_t)i);
        memcpy(ver + 4 * i, &w, 4);
    }
    printf("monitor %s: state %u, park reason %u, heartbeat %u, core 1 %s\n", ver, mrd(ST(state)), mrd(ST(park_reason)),
           mrd(ST(heartbeat)), cpu1_state());
    printf("phone: %u ms, at %08x cpsr %08x; flash changes %u, %u\n", mrd(ST(phone_ms)), mrd(ST(guest_pc)),
           mrd(ST(guest_cpsr)), mrd(ST(nor_gen)), mrd(ST(nand_gen)));
    for (uint32_t i = 0; i < N6230IT_N; i++)
        printf("%s %u  ", COUNTERS[i], mrd(ST(count) + 4 * i));
    putchar('\n');
    if (mrd(ST(park_reason)) == N6230IPARK_FATAL)
        for (uint32_t i = 0; i < 6; i++)
            printf("%s%08x", i ? " " : "fault: ", mrd(ST(fault) + 4 * i));
    putchar('\n');
    return 0;
}

static int cmd_log(int argc, char **argv)          // log [-f] [-n BYTES]
{
    uint32_t want = ~0u;
    int follow = 0;

    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-f"))
            follow = 1;
        else if (!strcmp(argv[i], "-n") && i + 1 < argc)
            want = num(argv[++i]);
    }
    log_print(stdout, want, follow);
    return 0;
}

static int cmd_power(uint32_t ms)
{
    if (!mon_live()) {
        puts("monitor not running");
        return 1;
    }
    catch_stop();
    mwr(ST(keys), 1u << N6230IK_POWER);
    usleep(ms * 1000u);
    return mwr(ST(keys), 0) != 0;
}

static int cmd_stats(void)
{
    uint32_t from[N6230IT_N];

    if (!mon_live()) {
        puts("monitor not running");
        return 1;
    }
    for (uint32_t i = 0; i < N6230IT_N; i++)
        from[i] = mrd(ST(count) + 4 * i);
    sleep(1);
    for (uint32_t i = 0; i < N6230IT_N; i++)
        printf("%s %u  ", COUNTERS[i], mrd(ST(count) + 4 * i) - from[i]);
    putchar('\n');
    return 0;
}

static int cmd_mailbox(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[2], "stats"))
        return cmd_stats();
    if (argc > 3 && !strcmp(argv[2], "cpuspeed"))
        return mwr(ST(speed), num(argv[3])) != 0;
    if (argc > 2 && strcmp(argv[2], "cpuspeed")) {
        printf("unknown command '%s'; n6230ictl cmd lists them\n", argv[2]);
        return 1;
    }
    puts("  stats     : the speed counters over one second\n"
         "  cpuspeed  N|0: instructions per ms, follow OSD");
    return 0;
}

int main(int argc, char **argv)
{
    const char *c = argc > 1 ? argv[1] : "help";

    if (!strcmp(c, "watch"))
        return cmd_watch();
    if (!strcmp(c, "install") && argc > 2) {
        put_file(F_INSTALL, argv[2]);
        return 0;
    }
    if (mem_open())
        return 1;
    if (!strcmp(c, "status"))
        return cmd_status();
    if (!strcmp(c, "fpga"))
        return cmd_fpga();
    if (!strcmp(c, "log"))
        return cmd_log(argc, argv);
    if (!strcmp(c, "cmd"))
        return cmd_mailbox(argc, argv);
    if (!strcmp(c, "press") && argc > 2)
        return cmd_press(argc - 1, argv + 1);
    if (!strcmp(c, "power"))
        return cmd_power(argc > 2 ? num(argv[2]) : 1500u);
    if (!strcmp(c, "record") && argc > 2)
        return cmd_record(argv[2], argc > 3 ? num(argv[3]) : 0);
    if (!strcmp(c, "replay") && argc > 2)
        return cmd_replay(argv[2]);
    if (!strcmp(c, "shot"))
        return cmd_shot(argc > 2 ? argv[2] : "/tmp/n6230i.png", argc > 3 ? num(argv[3]) : 2);
    if (!strcmp(c, "peek") && argc > 2)
        return cmd_peek(num(argv[2]), argc > 3 ? num(argv[3]) : 1);
    if (!strcmp(c, "poke") && argc > 3)
        return mwr(num(argv[2]) & ~3u, num(argv[3])) != 0;
    if (!strcmp(c, "fill") && argc > 4) {
        ddr_fill(num(argv[2]) & ~3u, num(argv[3]), num(argv[4]));
        return 0;
    }
    if (!strcmp(c, "dump") && argc > 4)
        return cmd_dump(num(argv[2]) & ~3u, num(argv[3]), argv[4]);
    return usage();
}
