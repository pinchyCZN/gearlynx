/*
 * GOZ debug scratch pad — Phase 2 mode-ptr probe (+5/+6 targets)
 * ==============================================================
 * Erase / rewrite as focus moves. Do NOT touch goz_debug.h.
 *
 * Goal: when type$01 +5/+6 changes (idle $294D / up $2A3A / down $29BE),
 * dump the word and first bytes at that guest address (code vs data?).
 *
 * Godmode: patch_game() forces CLC at $2381 every hook.
 * Log: B:\goz_debug_log.txt
 *
 * Script: in ship — idle, hold Up, release, hold Down, release,
 * hold Left (expect no mode change), tap A/B. Quit.
 */

#include "goz_debug.h"
#include "m6502.h"
#include "memory.h"

#include <stdio.h>

#define GOZ_LOG_PATH "B:\\goz_debug_log.txt"
#define GOZ_POOL_BASE 0x4450
#define GOZ_POOL_END  0x6200
#define GOZ_TYPE_PLAYER 0x01
#define GOZ_MAX_SAMPLES 200

static FILE* s_log = NULL;
static int s_log_cleared = 0;
static int s_boot_logged = 0;
static int s_samples = 0;
static int s_god_logged = 0;
static bool s_godmode = false; /* default OFF — die once to reach dock */
static u8 s_last_stage = 0xFF;
static u16 s_last_mode = 0;
static int s_have_mode = 0;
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
        "==== GOZ Phase2 mode-ptr probe (+5/+6 targets) ====\n"
        "Expect: idle/L/R=$294D  Up=$2A3A  Down=$29BE\n"
        "Dump: 32 bytes at mode word (is it code? table?)\n"
        "Script: idle; hold U; release; hold D; release; hold L; A/B taps.\n"
        "----\n");
    fflush(s_log);
    return s_log;
}

static u8 rb(Memory* m, u16 a)
{
    return m->Read<true>(a);
}

static void wb(Memory* m, u16 a, u8 v)
{
    m->Write<true>(a, v);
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

static void log_hex(FILE* f, Memory* m, u16 addr, int len)
{
    for (int i = 0; i < len; i++)
    {
        fprintf(f, "%02X", rb(m, (u16)(addr + i)));
        if (i + 1 < len)
            fputc(' ', f);
    }
}

/* FUN_2349 hit path: SEC ($38) at $2381; godmode forces CLC ($18). */
static void patch_game(Memory* m)
{
    if (s_godmode)
        wb(m, 0x2381, 0x18); // god mode
    else
        wb(m, 0x2381, 0x38); /* restore SEC when toggled off */
}

bool goz_godmode_get(void)
{
    return s_godmode;
}

void goz_godmode_set(bool enabled)
{
    s_godmode = enabled;
    s_god_logged = 0;
}

void goz_godmode_toggle(void)
{
    goz_godmode_set(!s_godmode);
}

static void log_mode_change(FILE* f, M6502* cpu, Memory* m, u16 pc,
    u16 player, u8 joy, u16 mode, u16 prev)
{
    M6502::M6502_State* s = cpu->GetState();
    char dirs[16];
    joy_dir_str(joy, dirs, (int)sizeof(dirs));

    u16 x = rw(m, (u16)(player + 7));
    u16 y = rw(m, (u16)(player + 9));
    u8 flags0 = rb(m, player);
    u8 flags1 = rb(m, (u16)(player + 1));

    /* LE word at mode addr, and next few words — often a vector table */
    u16 w0 = rw(m, mode);
    u16 w1 = rw(m, (u16)(mode + 2));
    u16 w2 = rw(m, (u16)(mode + 4));

    fprintf(f,
        "[mode] #%d tick=%llu PC=%04X joy=%02X[%s]\n"
        "  player@$%04X flags=%02X %02X  x=%04X y=%04X\n"
        "  +5/+6 %04X -> %04X\n"
        "  @$%04X words: %04X %04X %04X\n"
        "  @$%04X bytes: ",
        s_samples,
        (unsigned long long)s->total_ticks,
        (unsigned)pc,
        (unsigned)joy, dirs,
        (unsigned)player, (unsigned)flags0, (unsigned)flags1,
        (unsigned)x, (unsigned)y,
        (unsigned)prev, (unsigned)mode,
        (unsigned)mode, (unsigned)w0, (unsigned)w1, (unsigned)w2,
        (unsigned)mode);
    log_hex(f, m, mode, 32);
    fprintf(f, "\n\n");
    fflush(f);

    s_last_mode = mode;
    s_have_mode = 1;
    s_player_addr = player;
    s_samples++;
}

bool goz_debug_hook(M6502* cpu, Memory* memory, u16 pc)
{
    if (!cpu || !memory)
        return false;

    patch_game(memory);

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
            fprintf(f, "[post_pool_init] $3D=%04X\n\n",
                (unsigned)rw(memory, 0x003D));
            fflush(f);
            s_have_mode = 0;
            s_player_addr = 0;
        }
        return false;
    }

    if (pc != 0x0515)
        return false;

    if (!s_god_logged)
    {
        f = goz_log();
        if (f)
        {
            s_god_logged = 1;
            fprintf(f, "[godmode] %s ($2381=%s)\n\n",
                s_godmode ? "ON" : "OFF",
                s_godmode ? "$18 CLC" : "$38 SEC");
            fflush(f);
        }
    }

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
        s_have_mode = 0;
        s_player_addr = 0;
    }

    if (stage < 0x04)
        return false;

    u16 player = s_player_addr;
    if (!player || rb(memory, (u16)(player + 2)) != GOZ_TYPE_PLAYER)
        player = find_type(memory, GOZ_TYPE_PLAYER);
    if (!player)
        return false;

    u16 mode = rw(memory, (u16)(player + 5));
    if (s_have_mode && mode == s_last_mode)
        return false;

    f = goz_log();
    if (!f)
        return false;

    log_mode_change(f, cpu, memory, pc, player,
        rb(memory, 0xFCB0), mode, s_have_mode ? s_last_mode : 0);
    return false;
}
