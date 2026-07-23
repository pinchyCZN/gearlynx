/*
 * goz_debug_template.cpp — recoverable base for GearLynx GOZ probes
 * ================================================================
 *
 * PURPOSE
 *   goz_debug.cpp is a *scratch pad*: rewrite freely per probe. This file
 *   is the known-good skeleton if goz_debug.cpp is deleted/corrupted, or
 *   when starting a new probe from a clean slate.
 *
 * RECOVER
 *   Copy over the living scratch file (do NOT add this template to the
 *   Visual Studio project — only goz_debug.cpp is compiled):
 *     copy goz_debug_template.cpp goz_debug.cpp
 *   Then replace the DEMO PROBE section with the new focus.
 *
 * WORKFLOW (typical)
 *   1. Rewrite goz_debug.cpp probe body (keep godmode + log + helpers).
 *   2. Rebuild GearLynx Debug (GOZ_DEBUG_HOOK defined).
 *   3. Load savestate; toggle godmode from Debug menu if needed.
 *   4. Play the scenario; read B:\goz_debug_log.txt.
 *   5. Record findings in goz_pc/goz.c and/or code_overview.txt.
 *   6. Next probe: rewrite scratch again (or recover from this template).
 *
 * MSVC / Windows pitfall: do not name locals `near` or `far` — windef.h
 * macros erase them and break compile (C2513 / nonsense '?').
 *
 * HEADER (goz_debug.h) — do not delete; keep these declarations:
 *   bool goz_debug_hook(M6502* cpu, Memory* memory, u16 pc);
 *       // Called after each guest insn. pc = address of insn that just ran.
 *       // Return true to request debugger stop (usually return false).
 *   bool goz_godmode_get(void);
 *   void goz_godmode_set(bool enabled);
 *   void goz_godmode_toggle(void);
 *   void goz_debug_notify_state_load(void);
 *       // Call only on user savestate load (not runahead) — see emu.cpp.
 *
 * GODMODE
 *   patch_game(): when ON, write $18 (CLC) at $2381; when OFF, write
 *   $38 (SEC). Always write both — leftover CLC makes menu OFF useless.
 *
 * LOG
 *   Default path B:\goz_debug_log.txt — wipe once per emulator run, then
 *   append. Cap lines so probes cannot fill the disk.
 *
 * DEMO PROBE (below)
 *   Logs [state_load], known stage changes ($00 dock / $04 level), and a
 *   sparse [tick] with joy + player xy when stage is known. Replace that
 *   block when starting a real probe.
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
#define GOZ_MAX_LINES 200
#define GOZ_TICK_PERIOD 60 /* demo: one [tick] every N visits to frame PC */

/* ---- shared infrastructure (keep across probes) -------------------- */

static FILE* s_log = NULL;
static int s_log_cleared = 0;
static int s_lines = 0;
static bool s_godmode = false;
static u8 s_last_stage = 0xFF;
static u16 s_player_addr = 0;
static int s_need_player = 1;
static int s_tick_i = 0;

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
        "==== GOZ debug (template / demo) ====\n"
        "Replace DEMO PROBE in goz_debug.cpp for real work.\n"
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

/* Walk GoObj linked list from pool base; type at +2, next LE at +3/+4. */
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

/* $2F is also scratch — only treat known gameplay stage ids as real. */
static int is_known_stage(u8 s)
{
    return (s == 0x00 || s == 0x04);
}

static void patch_game(Memory* m)
{
    if (s_godmode)
        wb(m, 0x2381, 0x18); /* CLC — AABB miss */
    else
        wb(m, 0x2381, 0x38); /* SEC — normal hit */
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
    s_tick_i = 0;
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

/* ---- DEMO PROBE (replace from here down inside goz_debug_hook) ----- */

bool goz_debug_hook(M6502* cpu, Memory* memory, u16 pc)
{
    if (!cpu || !memory)
        return false;

    patch_game(memory);

    /* Soft reset / pool rebuild — drop cached player */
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
        if (f && s_lines < GOZ_MAX_LINES)
        {
            fprintf(f, "[stage] $2F %02X -> %02X PC=%04X\n\n",
                (unsigned)s_last_stage, (unsigned)stage, (unsigned)pc);
            fflush(f);
            s_lines++;
        }
        s_last_stage = stage;
        s_player_addr = 0;
        s_need_player = 1;
    }

    if (s_need_player)
        ensure_player(memory);

    /*
     * Demo sample point: end of player move block @$2E21 (after tilt FSM).
     * Swap this PC / condition for whatever the next probe needs.
     */
    if (pc == 0x2E21 && is_known_stage(stage) && s_lines < GOZ_MAX_LINES)
    {
        s_tick_i++;
        if ((s_tick_i % GOZ_TICK_PERIOD) != 0)
            return false;

        u8 joy = rb(memory, 0xFCB0);
        char dirs[16];
        joy_dir_str(joy, dirs, (int)sizeof(dirs));

        u16 x = 0, y = 0;
        if (s_player_addr)
        {
            x = rw(memory, (u16)(s_player_addr + 7));
            y = rw(memory, (u16)(s_player_addr + 9));
        }

        FILE* f = goz_log();
        if (f)
        {
            fprintf(f,
                "[tick] #%d st=%02X joy=%02X[%s] player@%04X xy=%04X,%04X "
                "$23=%02X $C8=%04X\n\n",
                s_lines,
                (unsigned)stage,
                (unsigned)joy, dirs,
                (unsigned)s_player_addr,
                (unsigned)x, (unsigned)y,
                (unsigned)rb(memory, 0x0023),
                (unsigned)rw(memory, 0x00C8));
            fflush(f);
            s_lines++;
        }
    }

    return false;
}
