// SPDX-License-Identifier: GPL-3.0-or-later
// The CPU speed limit (OSD "CPU speed"). The phone's code runs natively, several times as fast as on a real 6230i.
// While the limit is on it earns an instruction budget by the millisecond and pays for what it executes; when it is
// behind, the core sleeps. Any interrupt of the phone's ends such a sleep, so its drivers are served on time.
#include "mon.h"

#define LIM_6230I        47000u          // instructions/ms: Java benchmarks 13 % above and 5 % below a real 6230i's
#define LIM_START       (20ull * HZ)    // the phone starts at full speed
#define LIM_CHECK       (HZ / 20000u)   // the phone always runs this long between two sleeps
#define LIM_HOLD        (HZ / 500u)     // the longest sleep
#define LIM_CREDIT_MS   1               // time asleep earns no more than this: no bursts above the limit
#define LIM_DEBT_MS     16
#define STUB_COST       24u             // the instructions of a trap that lie outside the counted C code

// The A9 counts instructions as it renames them, the wrong path after a mispredicted branch too: 6.5 for each
enum { EV_INSTRUCTIONS = 0x68, EV_MISPREDICTS = 0x10 };
#define WRONG_PATH(m)   ((m) * 13u / 2u)

#define PER_MS          (HZ / 1000u)

static uint32_t g_ipm;                  // instructions a millisecond; 0 no limit
static uint32_t g_ins, g_misp;          // the counters as the phone was last left to run
static int64_t g_balance;               // instructions x PER_MS
static uint64_t g_paid_at, g_check_at;

static uint32_t counter(uint32_t n)
{
    MCR15(0, 9, 12, 5, n);
    isb();
    return MRC15(0, 9, 13, 2);
}

void limit_init(void)
{
    MCR15(0, 9, 12, 5, 0);
    isb();
    MCR15(0, 9, 13, 1, EV_INSTRUCTIONS);
    MCR15(0, 9, 12, 5, 1);
    isb();
    MCR15(0, 9, 13, 1, EV_MISPREDICTS);
    MCR15(0, 9, 12, 0, 1);              // on
    MCR15(0, 9, 12, 1, 3);
    isb();
    g_ipm = 0;
}

// at the start of every trap: what the phone executed since limit_out
void limit_in(void)
{
    uint32_t n, wrong;

    if (!g_ipm)
        return;
    n = counter(0) - g_ins;
    wrong = WRONG_PATH(counter(1) - g_misp) + STUB_COST;
    if (n > wrong)
        g_balance -= (int64_t)(n - wrong) * PER_MS;
}

// at its end
void limit_out(void)
{
    if (!g_ipm)
        return;
    g_ins = counter(0);
    g_misp = counter(1);
}

static void earn(void)
{
    int64_t credit = (int64_t)LIM_CREDIT_MS * g_ipm * PER_MS, debt = (int64_t)LIM_DEBT_MS * g_ipm * PER_MS;

    g_balance += (int64_t)(g_now - g_paid_at) * g_ipm;
    g_paid_at = g_now;
    if (g_balance > credit)
        g_balance = credit;
    if (g_balance < -debt)
        g_balance = -debt;
}

// once a millisecond: the OSD's choice, or n6230ictl's (speed)
void limit_tick(void)
{
    static const uint16_t percent[8] = { 100, 150, 200, 300, 0, 100, 100, 100 };    // 4: unlimited
    uint32_t osd = rd32(MON_VA_OF(PL_CORE_MAGIC)) == N6230I_CORE_MAGIC ?
                   rd32(MON_VA_OF(PL_CORE_KEYS)) >> PL_KEYS_SPEED & 7u : 0;
    uint32_t ipm = ST->speed ? ST->speed : LIM_6230I * percent[osd] / 100u;

    if (g_now < LIM_START || ST->speed == N6230I_SPEED_FREE || install_running())
        ipm = 0;
    if (ipm == g_ipm)
        return;
    mlog("CPU speed: %u instructions a millisecond%s", ipm, ipm ? "" : ", no limit");
    g_ipm = ipm;
    g_balance = 0;
    g_paid_at = g_check_at = g_now;
    limit_out();
}

// The phone is about to run on: until when it must sleep first, to be on time. 0: it need not
uint64_t limit_sleep(void)
{
    if (!g_ipm || g_now < g_check_at)
        return 0;
    earn();
    if (g_balance >= 0)
        return 0;
    uint64_t t = (uint64_t)-g_balance / g_ipm + 1u;

    return g_now + (t < LIM_HOLD ? t : LIM_HOLD);
}

// It runs: when to look again
uint64_t limit_next(void)
{
    if (!g_ipm)
        return ~0ull;
    if (g_now >= g_check_at)
        g_check_at = g_now + LIM_CHECK;
    return g_check_at;
}
