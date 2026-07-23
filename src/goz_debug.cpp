/*
 * GOZ debug scratch — exhaust kill vs body
 * ========================================
 * Soft bump DONE ($1E/$1F). Find how rear flame kills hostiles.
 *
 * Godmode ON (default in this probe; confirm Debug menu ON).
 *   1) Level save.
 *   2) Sit in sine-chain; let enemies die on exhaust.
 *   3) Stop after several kills.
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
#define GOZ_MAX_LINES 100
#define GOZ_TRACK 40

static FILE* s_log = NULL;
static int s_log_cleared = 0;
static int s_lines = 0;
static bool s_godmode = true;
static u8 s_last_stage = 0xFF;
static u16 s_player_addr = 0;
static u16 s_t04 = 0;
static int s_need_player = 1;

static u16 s_prev_a[GOZ_TRACK];
static u8 s_prev_t[GOZ_TRACK];
static u16 s_prev_x[GOZ_TRACK], s_prev_y[GOZ_TRACK];
static int s_prev_n = 0;
static int s_have_prev = 0;
static int s_gone_n = 0;
static int s_chg_n = 0;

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
        "==== GOZ exhaust kill vs body ====\n"
        "Godmode ON. Sit in chain; stop after several exhaust kills.\n"
        "----\n");
    fflush(s_log);
    return s_log;
}

static u8 rb(Memory* m, u16 a) { return m->Read<true>(a); }
static void wb(Memory* m, u16 a, u8 v) { m->Write<true>(a, v); }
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

static int is_known_stage(u8 s) { return (s == 0x00 || s == 0x04); }

static void patch_game(Memory* m)
{
    if (s_godmode)
        wb(m, 0x2381, 0x18);
    else
        wb(m, 0x2381, 0x38);
}

bool goz_godmode_get(void) { return s_godmode; }
void goz_godmode_set(bool enabled) { s_godmode = enabled; }
void goz_godmode_toggle(void) { s_godmode = !s_godmode; }

void goz_debug_notify_state_load(void)
{
    s_player_addr = 0;
    s_t04 = 0;
    s_need_player = 1;
    s_last_stage = 0xFF;
    s_prev_n = 0;
    s_have_prev = 0;
    s_gone_n = 0;
    s_chg_n = 0;
    FILE* f = goz_log();
    if (f)
    {
        fprintf(f, "[state_load] godmode=%d\n\n", s_godmode ? 1 : 0);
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

static void emit(const char* tag, const char* body)
{
    if (s_lines >= GOZ_MAX_LINES)
        return;
    FILE* f = goz_log();
    if (!f)
        return;
    fprintf(f, "[%s] #%d %s\n\n", tag, s_lines, body);
    fflush(f);
    s_lines++;
}

static void scan(Memory* m)
{
    if (!s_player_addr)
        return;
    if (rb(m, (u16)(s_player_addr + 2)) != GOZ_TYPE_PLAYER)
    {
        s_player_addr = 0;
        s_need_player = 1;
        return;
    }

    if (!s_t04 || rb(m, (u16)(s_t04 + 2)) != 0x04)
        s_t04 = find_type(m, 0x04);

    u16 px = rw(m, (u16)(s_player_addr + 7));
    u16 py = rw(m, (u16)(s_player_addr + 9));
    u16 ex = s_t04 ? rw(m, (u16)(s_t04 + 7)) : px;
    u16 ey = s_t04 ? rw(m, (u16)(s_t04 + 9)) : py;

    u16 cur_a[GOZ_TRACK];
    u8 cur_t[GOZ_TRACK];
    u16 cur_x[GOZ_TRACK], cur_y[GOZ_TRACK];
    int cur_n = 0;

    u16 p = GOZ_POOL_BASE;
    for (int hops = 0; hops < 80 && cur_n < GOZ_TRACK; hops++)
    {
        if (!in_pool(p))
            break;
        u8 t = rb(m, (u16)(p + 2));
        if (t == 0xFF)
            break;
        if (t == 0x11 || t == 0x2D || t == 0x0B || t == 0x66 || t == 0x07)
        {
            u16 x = rw(m, (u16)(p + 7));
            u16 y = rw(m, (u16)(p + 9));
            int dxp = (int)(short)(u16)(x - px);
            int dyp = (int)(short)(u16)(y - py);
            if (dxp > -50 && dxp < 55 && dyp > -40 && dyp < 40)
            {
                cur_a[cur_n] = p;
                cur_t[cur_n] = t;
                cur_x[cur_n] = x;
                cur_y[cur_n] = y;
                cur_n++;
            }
        }
        u16 n = rw(m, (u16)(p + 3));
        if (n == p || n == 0)
            break;
        p = n;
    }

    if (!s_have_prev)
    {
        char buf[80];
        snprintf(buf, sizeof(buf),
            "init pl=%04X,%04X exh@%04X=%04X,%04X",
            (unsigned)px, (unsigned)py, (unsigned)s_t04,
            (unsigned)ex, (unsigned)ey);
        emit("st", buf);
    }
    else
    {
        for (int i = 0; i < s_prev_n; i++)
        {
            int found = -1;
            for (int j = 0; j < cur_n; j++)
            {
                if (cur_a[j] == s_prev_a[i])
                {
                    found = j;
                    break;
                }
            }
            int dxe = (int)(short)(u16)(s_prev_x[i] - ex);
            int dye = (int)(short)(u16)(s_prev_y[i] - ey);
            int dxp = (int)(short)(u16)(s_prev_x[i] - px);
            int dyp = (int)(short)(u16)(s_prev_y[i] - py);
            int near_e = (dxe > -20 && dxe < 24 && dye > -18 && dye < 18);
            int near_p = (dxp > -28 && dxp < 36 && dyp > -22 && dyp < 22);

            if (found < 0)
            {
                if ((s_prev_t[i] == 0x11 || s_prev_t[i] == 0x2D) &&
                    (near_e || near_p) && s_gone_n < 40)
                {
                    s_gone_n++;
                    char buf[120];
                    snprintf(buf, sizeof(buf),
                        "GONE t%02X@%04X %s dE=%+d,%+d dP=%+d,%+d",
                        (unsigned)s_prev_t[i], (unsigned)s_prev_a[i],
                        near_e ? "exh" : "body",
                        dxe, dye, dxp, dyp);
                    emit("gone", buf);
                }
            }
            else if (cur_t[found] != s_prev_t[i] && s_chg_n < 40)
            {
                s_chg_n++;
                dxe = (int)(short)(u16)(cur_x[found] - ex);
                dye = (int)(short)(u16)(cur_y[found] - ey);
                char buf[120];
                snprintf(buf, sizeof(buf),
                    "t%02X->%02X@%04X %s dE=%+d,%+d dP=%+d,%+d",
                    (unsigned)s_prev_t[i], (unsigned)cur_t[found],
                    (unsigned)cur_a[found],
                    near_e ? "exh" : "body",
                    dxe, dye,
                    (int)(short)(u16)(cur_x[found] - px),
                    (int)(short)(u16)(cur_y[found] - py));
                emit("chg", buf);
            }
        }
    }

    s_prev_n = cur_n;
    for (int i = 0; i < cur_n; i++)
    {
        s_prev_a[i] = cur_a[i];
        s_prev_t[i] = cur_t[i];
        s_prev_x[i] = cur_x[i];
        s_prev_y[i] = cur_y[i];
    }
    s_have_prev = 1;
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
            fprintf(f, "[stage] %02X->%02X\n\n",
                (unsigned)s_last_stage, (unsigned)stage);
            fflush(f);
        }
        s_last_stage = stage;
        s_player_addr = 0;
        s_t04 = 0;
        s_need_player = 1;
        s_have_prev = 0;
        s_prev_n = 0;
    }

    if (s_need_player)
        ensure_player(memory);

    if (pc == 0x20C4 && s_lines < GOZ_MAX_LINES)
    {
        static int s_c = 0;
        if (s_c < 10)
        {
            s_c++;
            char buf[80];
            snprintf(buf, sizeof(buf),
                "JSR $217C from $20C4 $1E=%02X $1F=%02X",
                (unsigned)rb(memory, 0x001E),
                (unsigned)rb(memory, 0x001F));
            emit("hit4", buf);
        }
    }

    if (stage == 0x04 && pc == 0x2E21)
        scan(memory);

    return false;
}
