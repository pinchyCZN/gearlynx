/*
 * GOZ debug scratch — L06 confirmed hits only
 * ===========================================
 * Prior logs = 2349 *entry* (many misses). Now: SEC after 2349,
 * $1E/$1F knock edges, $22CD. Find what actually hurts on floor.
 *
 * Steps:
 *   1. Rebuild; load level06; godmode ON; over the floor.
 *   2. Godmode OFF; touch floor (then dome OK). Stop after damage.
 *
 * Log: B:\goz_debug_log.txt
 */

#include "goz_debug.h"
#include "m6502.h"
#include "memory.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#define GOZ_LOG_PATH "B:\\goz_debug_log.txt"
#define GOZ_MAX_LINES 80
#define GOZ_POOL_BASE 0x4450
#define GOZ_POOL_END  0x6200
#define GOZ_OBJ_SIZE  0x27

static FILE* s_log = NULL;
static int s_log_cleared = 0;
static int s_lines = 0;
static bool s_godmode = true;
static int s_armed = 0;
static int s_pending_state_arm = 0;
static int s_evt = 0;
static int s_last_god = -1;
static u8 s_last_1e = 0;
static u8 s_last_1f = 0;
static int s_have_knock = 0;
static Memory* s_mem = NULL;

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
        "==== GOZ L06 confirmed hits ====\n"
        "SEC-2349 / knock / 22CD only.\n"
        "----\n");
    fflush(s_log);
    return s_log;
}

static u8 rb(Memory* m, u16 a) { return m->Read<true>(a); }
static void wb(Memory* m, u16 a, u8 v) { m->Write<true>(a, v); }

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

static void log_line(FILE* f, const char* fmt, ...)
{
    if (!f || s_lines >= GOZ_MAX_LINES)
        return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fflush(f);
    s_lines++;
}

static void try_arm(Memory* m, const char* why)
{
    if (rb(m, 0x2F) == 0x06 && rb(m, 0x62) == 0)
    {
        s_armed = 1;
        s_evt = 0;
        s_last_god = -1;
        s_have_knock = 0;
        s_pending_state_arm = 0;
        FILE* f = goz_log();
        log_line(f, "[arm] %s\n", why);
    }
}

void goz_debug_notify_state_load(void)
{
    FILE* f = goz_log();
    if (f)
    {
        fprintf(f, "\n[state_load]\n");
        fflush(f);
    }
    s_lines = 0;
    s_armed = 0;
    s_evt = 0;
    s_last_god = -1;
    s_have_knock = 0;
    s_pending_state_arm = 1;
    if (s_mem)
        try_arm(s_mem, "state_load");
}

static int in_pool(u16 p)
{
    return p >= GOZ_POOL_BASE && p < GOZ_POOL_END;
}

static u16 find_player(Memory* m)
{
    for (int i = 0; i < 192; i++)
    {
        u16 b = (u16)(GOZ_POOL_BASE + i * GOZ_OBJ_SIZE);
        if (b + GOZ_OBJ_SIZE > GOZ_POOL_END)
            break;
        if (rb(m, (u16)(b + 4)) == 0xFF)
            continue;
        if (rb(m, (u16)(b + 2)) == 0x01)
            return b;
    }
    return 0;
}

static void log_obj(FILE* f, const char* tag, Memory* m, u16 p, u8 t)
{
    u16 pl = find_player(m);
    u16 px = 0, py = 0;
    if (pl)
    {
        px = (u16)(rb(m, (u16)(pl + 7)) | (rb(m, (u16)(pl + 8)) << 8));
        py = (u16)(rb(m, (u16)(pl + 9)) | (rb(m, (u16)(pl + 10)) << 8));
    }
    if (!in_pool(p))
    {
        log_line(f, "[%s] t=%02X@%04X ply=%04X,%04X 67=%02X\n",
            tag, t, p, px, py, rb(m, 0x67));
        return;
    }
    log_line(f,
        "[%s] t=%02X@%04X mode=%04X xy=%04X,%04X ext=%02X%02X%02X%02X "
        "ply=%04X,%04X 67=%02X 1E=%02X 1F=%02X\n",
        tag, t, p,
        (u16)(rb(m, (u16)(p + 5)) | (rb(m, (u16)(p + 6)) << 8)),
        (u16)(rb(m, (u16)(p + 7)) | (rb(m, (u16)(p + 8)) << 8)),
        (u16)(rb(m, (u16)(p + 9)) | (rb(m, (u16)(p + 10)) << 8)),
        rb(m, (u16)(p + 0x1B)), rb(m, (u16)(p + 0x1C)),
        rb(m, (u16)(p + 0x1D)), rb(m, (u16)(p + 0x1E)),
        px, py, rb(m, 0x67), rb(m, 0x1E), rb(m, 0x1F));
}

bool goz_debug_hook(M6502* cpu, Memory* memory, u16 pc)
{
    Memory* m = memory;
    s_mem = m;
    patch_game(m);

    if (s_pending_state_arm && !s_armed)
        try_arm(m, "state_load");
    if (!s_armed || s_evt >= 50)
        return false;

    if ((int)s_godmode != s_last_god)
    {
        FILE* f = goz_log();
        log_line(f, "[god] ->%d\n", s_godmode ? 1 : 0);
        s_last_god = s_godmode ? 1 : 0;
        s_evt++;
    }
    if (s_godmode)
        return false;

    u16 p = (u16)(rb(m, 0x3E) << 8 | rb(m, 0x3D));
    u8 t = in_pool(p) ? rb(m, (u16)(p + 2)) : 0xFF;
    FILE* f = goz_log();

    /* After FUN_2349 RTS — next insn often BCS/BCC at caller.
       Hook exit: $2383 is CLC path / $2381 was SEC (god patches $2381).
       Real exit: success falls through to SEC @ $2381 then RTS;
       miss CLC @ $2383 RTS. Hook pc== after RTS returns — use $2381/$2383
       when those insns complete. */
    /* FUN_2349 end: hit path = SEC @$2381; miss = CLC @$2383.
       Godmode patches $2381→CLC; we already skip when god ON. */
    if (pc == 0x2381)
    {
        log_obj(f, "HIT", m, p, t);
        s_evt++;
    }

    /* Knock impulse edges */
    if (pc == 0x0576)
    {
        u8 e = rb(m, 0x1E), n = rb(m, 0x1F);
        if (!s_have_knock)
        {
            s_last_1e = e;
            s_last_1f = n;
            s_have_knock = 1;
        }
        else if (e != s_last_1e || n != s_last_1f)
        {
            if (e || n || s_last_1e || s_last_1f)
            {
                log_line(f, "[knock] 1E %02X->%02X 1F %02X->%02X 67=%02X t=%02X\n",
                    s_last_1e, e, s_last_1f, n, rb(m, 0x67), t);
                log_obj(f, "knockobj", m, p, t);
                s_evt += 2;
            }
            s_last_1e = e;
            s_last_1f = n;
        }
    }

    if (pc == 0x217C)
    {
        log_obj(f, "217C", m, p, t);
        s_evt++;
    }

    if (pc == 0x22CD)
    {
        log_obj(f, "22CD", m, p, t);
        s_evt++;
    }

    /* t$71 path: $2289 entry */
    if (pc == 0x2289 && t == 0x71)
    {
        log_obj(f, "71_2289", m, p, t);
        s_evt++;
    }

    return false;
}
