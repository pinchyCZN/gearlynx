/*
 * GOZ debug scratch pad — camera ($C8) + playfield clamps
 * ========================================================
 * After move FSM, guest @$2E49.. clamps player and scrolls $C8:
 *   X lo clamped to [$06,$8C] (when $62==0).
 *   Y vs camera: if (Y-$C8) < $2A → $C8 = Y-$2A;
 *                if (Y-$C8) >= $3D → $C8 = Y-$3D.
 *   Other Y caps ~$5D/$A2 seen in same block.
 *
 * Log: clamp STA hits, real $C8 changes, periodic xy+$C8 while moving.
 * Level-start save + godmode. Fly L/R to edges, then U/D across scroll.
 *
 * Log: B:\goz_debug_log.txt
 */

#include "goz_debug.h"
#include "m6502.h"
#include "memory.h"

#include <stdio.h>
#include <string.h>

#define GOZ_LOG_PATH "B:\\goz_debug_log.txt"
#define GOZ_POOL_BASE 0x4450
#define GOZ_POOL_END  0x6200
#define GOZ_TYPE_PLAYER 0x01
#define GOZ_MAX_LINES 180
#define GOZ_PERIOD 8

static FILE* s_log = NULL;
static int s_log_cleared = 0;
static int s_lines = 0;
static bool s_godmode = false;
static u8 s_last_stage = 0xFF;
static u16 s_player_addr = 0;
static int s_need_player = 1;

static u16 s_last_c8 = 0xFFFF;
static u16 s_last_x = 0xFFFF;
static u16 s_last_y = 0xFFFF;
static int s_frame_i = 0;
static u8 s_last_joy = 0;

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
        "==== GOZ camera/clamps ($C8 + X[$06,$8C]) ====\n"
        "Level: push L/R edges, then U/D to scroll. Note $C8 vs player Y.\n"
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
    if (n == 0)
        snprintf(out, out_n, "-");
}

static int is_known_stage(u8 s)
{
    return (s == 0x00 || s == 0x04);
}

static void patch_game(Memory* m)
{
    if (s_godmode)
        wb(m, 0x2381, 0x18);
    else
        wb(m, 0x2381, 0x38);
}

bool goz_godmode_get(void)
{
    return s_godmode;
}

void goz_godmode_set(bool enabled)
{
    s_godmode = enabled;
}

void goz_godmode_toggle(void)
{
    goz_godmode_set(!s_godmode);
}

void goz_debug_notify_state_load(void)
{
    s_player_addr = 0;
    s_need_player = 1;
    s_last_stage = 0xFF;
    s_last_c8 = 0xFFFF;
    s_last_x = 0xFFFF;
    s_last_y = 0xFFFF;
    s_frame_i = 0;
    FILE* f = goz_log();
    if (f)
    {
        fprintf(f, "[state_load]\n\n");
        fflush(f);
    }
}

static void ensure_player(Memory* m)
{
    if (s_player_addr && rb(m, (u16)(s_player_addr + 2)) == GOZ_TYPE_PLAYER)
        return;
    s_player_addr = find_type(m, GOZ_TYPE_PLAYER);
    if (s_player_addr)
        s_need_player = 0;
}

static void emit(Memory* m, u16 pc, const char* tag, const char* extra)
{
    if (s_lines >= GOZ_MAX_LINES)
        return;
    FILE* f = goz_log();
    if (!f)
        return;

    u16 x = 0, y = 0;
    if (s_player_addr)
    {
        x = rw(m, (u16)(s_player_addr + 7));
        y = rw(m, (u16)(s_player_addr + 9));
    }
    u16 c8 = rw(m, 0x00C8);
    u8 joy = rb(m, 0xFCB0);
    char dirs[16];
    joy_dir_str(joy, dirs, (int)sizeof(dirs));
    int y_rel = (int)(short)(u16)(y - c8);

    fprintf(f,
        "[%s] #%d st=%02X joy=%02X[%s] xy=%04X,%04X $C8=%04X yRel=%+d "
        "$62=%02X PC=%04X%s%s\n\n",
        tag, s_lines,
        (unsigned)rb(m, 0x002F),
        (unsigned)joy, dirs,
        (unsigned)x, (unsigned)y,
        (unsigned)c8, y_rel,
        (unsigned)rb(m, 0x0062),
        (unsigned)pc,
        extra && extra[0] ? " " : "",
        extra ? extra : "");
    fflush(f);
    s_lines++;
}

bool goz_debug_hook(M6502* cpu, Memory* memory, u16 pc)
{
    if (!cpu || !memory)
        return false;

    patch_game(memory);

    if (pc == 0x0804)
    {
        s_player_addr = 0;
        s_need_player = 1;
        return false;
    }

    u8 stage = rb(memory, 0x002F);
    if (is_known_stage(stage) && stage != s_last_stage)
    {
        FILE* f = goz_log();
        if (f)
        {
            fprintf(f, "[stage] $2F %02X -> %02X PC=%04X\n\n",
                (unsigned)s_last_stage, (unsigned)stage, (unsigned)pc);
            fflush(f);
        }
        s_last_stage = stage;
        s_player_addr = 0;
        s_need_player = 1;
    }

    if (s_need_player)
        ensure_player(memory);

    if (stage != 0x04)
        return false;

    /* X max clamp STA #$8C @$2E5D */
    if (pc == 0x2E5D)
    {
        emit(memory, pc, "clampXhi", "→$8C");
        return false;
    }
    /* X min clamp STA #$06 @$2E67 */
    if (pc == 0x2E67)
    {
        emit(memory, pc, "clampXlo", "→$06");
        return false;
    }

    /* $C8 camera follow / force writes (pc = insn that just ran) */
    if (pc == 0x2E8C || pc == 0x2EA9 || pc == 0x2EC8
        || pc == 0x2EDB || pc == 0x2EE9)
    {
        u16 c8 = rw(memory, 0x00C8);
        if (c8 != s_last_c8)
        {
            char extra[48];
            snprintf(extra, sizeof(extra), "%04X→%04X",
                (unsigned)s_last_c8, (unsigned)c8);
            emit(memory, pc, "cam", extra);
            s_last_c8 = c8;
        }
        return false;
    }

    /* Once per tilt-frame end: periodic snapshot if moved / $C8 changed */
    if (pc == 0x2E21)
    {
        s_frame_i++;
        s_last_joy = rb(memory, 0xFCB0);
        if (!s_player_addr)
            return false;

        u16 x = rw(memory, (u16)(s_player_addr + 7));
        u16 y = rw(memory, (u16)(s_player_addr + 9));
        u16 c8 = rw(memory, 0x00C8);
        int moved = (x != s_last_x) || (y != s_last_y) || (c8 != s_last_c8);
        int held = (s_last_joy & 0xF0) != 0;
        if (moved && held && (s_frame_i % GOZ_PERIOD) == 0)
        {
            emit(memory, pc, "pos", "");
            s_last_x = x;
            s_last_y = y;
            s_last_c8 = c8;
        }
        else if (c8 != s_last_c8)
        {
            emit(memory, pc, "cam", "");
            s_last_c8 = c8;
        }
        else
        {
            s_last_x = x;
            s_last_y = y;
        }
    }

    return false;
}
