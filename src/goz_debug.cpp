/*
 * GOZ debug scratch pad — Phase 2 +5/+6 probe (vel / facing)
 * ==========================================================
 * Erase / rewrite as focus moves. Do NOT touch goz_debug.h.
 *
 * Goal: decide what +5/+6 on type $01 means (velocity? facing? both?).
 * Method: sample when dpad/A/B or +5/+6 / x / y change; log joy + x/y + u56.
 *
 * Log: B:\goz_debug_log.txt
 *
 * Guest PCs: $0400 boot, $0804 post_pool, $0515 main_loop samples
 */

#include "goz_debug.h"
#include "m6502.h"
#include "memory.h"

#include <stdio.h>

#define GOZ_LOG_PATH "B:\\goz_debug_log.txt"
#define GOZ_POOL_BASE 0x4450
#define GOZ_POOL_END  0x6200
#define GOZ_TYPE_PLAYER 0x01
#define GOZ_MAX_SAMPLES 500

static FILE* s_log = NULL;
static int s_log_cleared = 0;
static int s_boot_logged = 0;
static int s_samples = 0;
static u8 s_last_stage = 0xFF;
static u8 s_last_joy = 0xFF;
static u16 s_last_x = 0;
static u16 s_last_y = 0;
static u16 s_last_u56 = 0;
static int s_have_last = 0;
static u16 s_player_addr = 0;

static FILE* goz_log(void)
{
    if (s_log)
        return s_log;

    if (!s_log_cleared)
    {
        FILE* wipe = fopen(GOZ_LOG_PATH, "w");
        if (wipe)
            fclose(wipe);
        s_log_cleared = 1;
    }

    s_log = fopen(GOZ_LOG_PATH, "a");
    if (!s_log)
        return NULL;

    fprintf(s_log,
        "==== GOZ Phase2 +5/+6 probe (vel/facing) ====\n"
        "Focus: type $01 +5/+6 vs joy and x/y\n"
        "Joy: UP=80 DOWN=40 LEFT=20 RIGHT=10 A=01 B=02\n"
        "Script:\n"
        "  1) Savestate just before ship entry; load it for this run.\n"
        "  2) Idle 1s (no input).\n"
        "  3) Tap LEFT once, release, wait 0.5s.\n"
        "  4) Tap RIGHT once, release, wait 0.5s.\n"
        "  5) Hold LEFT ~1s, release, wait 0.5s.\n"
        "  6) Hold RIGHT ~1s, release, wait 0.5s.\n"
        "  7) Same for UP then DOWN (tap, then hold).\n"
        "  8) Hold LEFT+UP diagonal ~1s, then RIGHT+DOWN ~1s.\n"
        "  9) While idle facing last dir: tap A twice, then B twice.\n"
        " 10) Quit emu.\n"
        "----\n");
    fflush(s_log);
    return s_log;
}

static u8 rb(Memory* m, u16 a)
{
    return m->Read<true>(a);
}

static u16 rw(Memory* m, u16 a)
{
    return (u16)rb(m, a) | ((u16)rb(m, (u16)(a + 1)) << 8);
}

static int in_pool(u16 p)
{
    return (p >= GOZ_POOL_BASE && p < GOZ_POOL_END);
}

static u16 find_type(Memory* m, u8 type)
{
    u16 p = GOZ_POOL_BASE;
    for (int hops = 0; hops < 64; hops++)
    {
        if (!in_pool(p))
            return 0;
        u8 t = rb(m, (u16)(p + 2));
        if (t == 0xFF)
            return 0;
        if (t == type)
            return p;
        u16 next = rw(m, (u16)(p + 3));
        if (next == p || next == 0)
            return 0;
        p = next;
    }
    return 0;
}

static void joy_dir_str(u8 joy, char* out, int out_n)
{
    int n = 0;
    if (joy & 0x80) n += snprintf(out + n, out_n - n, "U");
    if (joy & 0x40) n += snprintf(out + n, out_n - n, "D");
    if (joy & 0x20) n += snprintf(out + n, out_n - n, "L");
    if (joy & 0x10) n += snprintf(out + n, out_n - n, "R");
    if (joy & 0x01) n += snprintf(out + n, out_n - n, "A");
    if (joy & 0x02) n += snprintf(out + n, out_n - n, "B");
    if (n == 0)
        snprintf(out, out_n, "-");
}

static s16 sdelta16(u16 cur, u16 prev)
{
    return (s16)(cur - prev);
}

static void log_sample(FILE* f, M6502* cpu, Memory* m, u16 pc, u16 player, u8 joy)
{
    M6502::M6502_State* s = cpu->GetState();
    u16 x = rw(m, (u16)(player + 7));
    u16 y = rw(m, (u16)(player + 9));
    u16 u56 = rw(m, (u16)(player + 5));
    u8 u5 = rb(m, (u16)(player + 5));
    u8 u6 = rb(m, (u16)(player + 6));
    u8 flags0 = rb(m, player);
    u8 flags1 = rb(m, (u16)(player + 1));
    u8 stage = rb(m, 0x002F);

    char dirs[16];
    joy_dir_str(joy, dirs, (int)sizeof(dirs));

    s16 dx = s_have_last ? sdelta16(x, s_last_x) : 0;
    s16 dy = s_have_last ? sdelta16(y, s_last_y) : 0;
    s16 d56 = s_have_last ? sdelta16(u56, s_last_u56) : 0;

    fprintf(f,
        "[u56] #%d tick=%llu PC=%04X stage=%02X joy=%02X[%s]\n"
        "  @$%04X flags=%02X %02X  +5/+6=%02X %02X word=%04X (d=%+d)\n"
        "  x=%04X (dx=%+d)  y=%04X (dy=%+d)\n",
        s_samples,
        (unsigned long long)s->total_ticks,
        (unsigned)pc,
        (unsigned)stage,
        (unsigned)joy,
        dirs,
        (unsigned)player,
        (unsigned)flags0, (unsigned)flags1,
        (unsigned)u5, (unsigned)u6, (unsigned)u56, (int)d56,
        (unsigned)x, (int)dx,
        (unsigned)y, (int)dy);

    fflush(f);

    s_last_joy = joy;
    s_last_x = x;
    s_last_y = y;
    s_last_u56 = u56;
    s_have_last = 1;
    s_player_addr = player;
    s_samples++;
}

bool goz_debug_hook(M6502* cpu, Memory* memory, u16 pc)
{
    if (!cpu || !memory)
        return false;

    FILE* f = NULL;

    if (pc == 0x0400 && !s_boot_logged)
    {
        f = goz_log();
        if (f)
        {
            s_boot_logged = 1;
            fprintf(f, "[boot] tick=%llu\n\n",
                (unsigned long long)cpu->GetState()->total_ticks);
            fflush(f);
        }
        return false;
    }

    if (pc == 0x0804)
    {
        f = goz_log();
        if (f)
        {
            fprintf(f, "[post_pool_init] $3D=%04X $36=%02X\n\n",
                (unsigned)rw(memory, 0x003D),
                (unsigned)rb(memory, 0x0036));
            fflush(f);
            s_have_last = 0;
            s_player_addr = 0;
            s_last_joy = 0xFF;
        }
        return false;
    }

    if (pc != 0x0515)
        return false;

    if (s_samples >= GOZ_MAX_SAMPLES)
        return false;

    u8 stage = rb(memory, 0x002F);
    if (stage != s_last_stage)
    {
        f = goz_log();
        if (f)
        {
            fprintf(f, "[stage] $2F %02X -> %02X\n\n",
                (unsigned)s_last_stage, (unsigned)stage);
            fflush(f);
        }
        s_last_stage = stage;
        s_have_last = 0;
        s_player_addr = 0;
    }

    if (stage < 0x04)
        return false;

    u16 player = s_player_addr;
    if (!player || rb(memory, (u16)(player + 2)) != GOZ_TYPE_PLAYER)
        player = find_type(memory, GOZ_TYPE_PLAYER);
    if (!player)
        return false;

    u8 joy = rb(memory, 0xFCB0);
    u16 x = rw(memory, (u16)(player + 7));
    u16 y = rw(memory, (u16)(player + 9));
    u16 u56 = rw(memory, (u16)(player + 5));

    int joy_changed = (joy != s_last_joy);
    int u56_changed = !s_have_last || (u56 != s_last_u56);
    int pos_changed = !s_have_last || (x != s_last_x) || (y != s_last_y);

    /* Always log joy edges (incl. A/B) and +5/+6 changes.
     * While dpad held, also log position motion so we can correlate. */
    int dpad = (joy & 0xF0) != 0;
    if (!joy_changed && !u56_changed && !(dpad && pos_changed))
        return false;

    /* Cap motion spam while holding: every other pos-only sample */
    if (!joy_changed && !u56_changed && dpad && pos_changed)
    {
        static int hold_skip;
        if ((++hold_skip & 1) != 0)
            return false;
    }

    f = goz_log();
    if (!f)
        return false;

    log_sample(f, cpu, memory, pc, player, joy);
    return false;
}
