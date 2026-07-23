/*
 * GOZ debug scratch pad — tilt / dock field probe
 * ================================================
 * Erase / rewrite as focus moves. Do NOT touch goz_debug.h unless API changes.
 *
 * Savestate note: load never hits $0400/$0804. Do not require those.
 * Sampling must not depend only on $0515 — dock/load may sit elsewhere.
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
#define GOZ_OBJ_SIZE  0x27
#define GOZ_MAX_SAMPLES 800
/* Rough frame-ish cadence when not on a known loop PC (~insns/frame varies). */
#define GOZ_LOOSE_HB_INSNS 25000
#define GOZ_LOOSE_AFTER_LOAD 120 /* loose heartbeats after load, then prefer loop PCs */

static FILE* s_log = NULL;
static int s_log_cleared = 0;
static int s_boot_logged = 0;
static int s_samples = 0;
static int s_god_logged = 0;
static bool s_godmode = false;
static u8 s_last_stage = 0xFF;
static u8 s_last_joy = 0xFF;
static u16 s_player_addr = 0;
static u8 s_last_obj[GOZ_OBJ_SIZE];
static int s_have_obj = 0;
static int s_force_sample = 0;
static int s_post_load_dump = 0; /* dump PC/stage on next insn after load */
static int s_loose_left = 0;     /* remaining loose (any-PC) heartbeats */
static u32 s_insn_since_hb = 0;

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
        "==== GOZ tilt/dock field probe (v3 any-PC after load) ====\n"
        "Frame PCs: $0501/$0515. After load: sample any PC + dump.\n"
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

static void read_obj(Memory* m, u16 addr, u8* dst)
{
    for (int i = 0; i < GOZ_OBJ_SIZE; i++)
        dst[i] = rb(m, (u16)(addr + i));
}

static void log_hex(FILE* f, const u8* b, int len)
{
    for (int i = 0; i < len; i++)
    {
        fprintf(f, "%02X", b[i]);
        if (i + 1 < len)
            fputc(' ', f);
    }
}

static void patch_game(Memory* m)
{
    if (s_godmode)
        wb(m, 0x2381, 0x18);
    else
        wb(m, 0x2381, 0x38);
}

static int is_frame_pc(u16 pc)
{
    return (pc == 0x0501 || pc == 0x0515);
}

static void reset_probe_tracking(void)
{
    s_have_obj = 0;
    s_player_addr = 0;
    s_last_joy = 0xFF;
    s_force_sample = 1;
    s_insn_since_hb = 0;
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

void goz_debug_notify_state_load(void)
{
    reset_probe_tracking();
    s_post_load_dump = 1;
    s_loose_left = GOZ_LOOSE_AFTER_LOAD;
    s_last_stage = 0xFF; /* force [stage] on first sample path */
    FILE* f = goz_log();
    if (f)
    {
        fprintf(f, "[state_load] probe re-armed (loose=%d)\n\n", s_loose_left);
        fflush(f);
    }
}

static void log_sample(FILE* f, M6502* cpu, Memory* m, u16 pc, u16 player,
    u8 joy, const char* why, const u8* cur, const u8* prev)
{
    M6502::M6502_State* s = cpu->GetState();
    char dirs[16];
    joy_dir_str(joy, dirs, (int)sizeof(dirs));

    u16 mode = (u16)cur[5] | ((u16)cur[6] << 8);
    u16 x = (u16)cur[7] | ((u16)cur[8] << 8);
    u16 y = (u16)cur[9] | ((u16)cur[10] << 8);

    fprintf(f,
        "[tilt] #%d tick=%llu PC=%04X why=%s joy=%02X[%s] god=%d stage=%02X\n"
        "  @$%04X flags=%02X %02X type=%02X  +5/+6=%04X  x=%04X y=%04X\n"
        "  raw: ",
        s_samples,
        (unsigned long long)s->total_ticks,
        (unsigned)pc,
        why,
        (unsigned)joy, dirs,
        s_godmode ? 1 : 0,
        (unsigned)rb(m, 0x002F),
        (unsigned)player,
        (unsigned)cur[0], (unsigned)cur[1], (unsigned)cur[2],
        (unsigned)mode, (unsigned)x, (unsigned)y);
    log_hex(f, cur, GOZ_OBJ_SIZE);
    fprintf(f, "\n");

    if (prev)
    {
        int any = 0;
        fprintf(f, "  delta:");
        for (int i = 0; i < GOZ_OBJ_SIZE; i++)
        {
            if (cur[i] != prev[i])
            {
                fprintf(f, " +%02X:%02X->%02X", i, prev[i], cur[i]);
                any = 1;
            }
        }
        if (!any)
            fprintf(f, " (none)");
        fprintf(f, "\n");
    }

    fprintf(f, "\n");
    fflush(f);

    memcpy(s_last_obj, cur, GOZ_OBJ_SIZE);
    s_have_obj = 1;
    s_last_joy = joy;
    s_player_addr = player;
    s_samples++;
    s_force_sample = 0;
    s_insn_since_hb = 0;
}

static void try_sample(M6502* cpu, Memory* memory, u16 pc, const char* why_force)
{
    FILE* f;

    if (!s_god_logged)
    {
        f = goz_log();
        if (f)
        {
            s_god_logged = 1;
            fprintf(f, "[godmode] %s\n\n", s_godmode ? "ON" : "OFF");
            fflush(f);
        }
    }

    u8 stage = rb(memory, 0x002F);
    if (stage != s_last_stage)
    {
        f = goz_log();
        if (f)
        {
            fprintf(f, "[stage] $2F %02X -> %02X (at PC=%04X)\n\n",
                (unsigned)s_last_stage, (unsigned)stage, (unsigned)pc);
            fflush(f);
        }
        s_last_stage = stage;
        /* Keep force_sample if we are mid post-load; still reset obj cache. */
        s_have_obj = 0;
        s_player_addr = 0;
        s_last_joy = 0xFF;
    }

    u8 joy = rb(memory, 0xFCB0);
    int joy_edge = (joy != s_last_joy);

    u16 player = s_player_addr;
    if (!player || rb(memory, (u16)(player + 2)) != GOZ_TYPE_PLAYER)
        player = find_type(memory, GOZ_TYPE_PLAYER);

    if (!player)
    {
        if (s_force_sample || why_force || joy_edge)
        {
            f = goz_log();
            if (f)
            {
                fprintf(f,
                    "[tilt] #%d why=no_player PC=%04X stage=%02X joy=%02X "
                    "$3D=%04X force=%d\n\n",
                    s_samples, (unsigned)pc, (unsigned)stage, (unsigned)joy,
                    (unsigned)rw(memory, 0x003D), s_force_sample);
                fflush(f);
                s_samples++;
                s_force_sample = 0;
                s_last_joy = joy;
                s_insn_since_hb = 0;
            }
        }
        return;
    }

    u8 cur[GOZ_OBJ_SIZE];
    read_obj(memory, player, cur);

    int obj_changed = !s_have_obj || (memcmp(cur, s_last_obj, GOZ_OBJ_SIZE) != 0);

    if (!s_force_sample && !why_force && !obj_changed && !joy_edge && s_have_obj)
        return;

    if (s_samples >= GOZ_MAX_SAMPLES && !s_force_sample && !joy_edge && !why_force)
        return;

    const char* why;
    if (why_force)
        why = why_force;
    else if (s_force_sample)
        why = "state_load";
    else if (!s_have_obj)
        why = "first";
    else if (joy_edge && obj_changed)
        why = "joy+obj";
    else if (joy_edge)
        why = "joy";
    else
        why = "obj";

    f = goz_log();
    if (!f)
        return;

    log_sample(f, cpu, memory, pc, player, joy, why, cur,
        s_have_obj ? s_last_obj : NULL);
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
        }
        reset_probe_tracking();
        return false;
    }

    /* First insn after savestate: where are we really? */
    if (s_post_load_dump)
    {
        s_post_load_dump = 0;
        f = goz_log();
        if (f)
        {
            u8 stage = rb(memory, 0x002F);
            u8 joy = rb(memory, 0xFCB0);
            u16 player = find_type(memory, GOZ_TYPE_PLAYER);
            fprintf(f,
                "[post_load] PC=%04X stage=$2F=%02X joy=%02X player=%04X "
                "$3D=%04X halted=%d\n\n",
                (unsigned)pc,
                (unsigned)stage,
                (unsigned)joy,
                (unsigned)player,
                (unsigned)rw(memory, 0x003D),
                cpu->GetState()->halted ? 1 : 0);
            fflush(f);
        }
        try_sample(cpu, memory, pc, "post_load");
        return false;
    }

    int frame = is_frame_pc(pc);
    s_insn_since_hb++;

    int loose_hb = 0;
    if (s_loose_left > 0 && s_insn_since_hb >= GOZ_LOOSE_HB_INSNS)
    {
        loose_hb = 1;
        s_loose_left--;
        s_insn_since_hb = 0;
    }

    /* Prefer $0501/$0515; after load also loose heartbeats. Joy edges: any PC. */
    if (!frame && !loose_hb && !s_force_sample)
    {
        u8 joy = rb(memory, 0xFCB0);
        if (!s_have_obj || joy == s_last_joy)
            return false;
        /* joy changed — sample even if loop PC never appears (dock/load). */
    }

    try_sample(cpu, memory, pc, loose_hb ? "loose_hb" : NULL);
    return false;
}
