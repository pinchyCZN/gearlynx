/*
 * GOZ debug scratch pad — exhaust kill via $11 type change
 * =========================================================
 * FUN_2349 is hostile→player ($2D/$66 vs $01), not flame→enemy.
 * This probe watches type $11 slots: when type byte leaves $11 while
 * near the player, log [kill] (likely exhaust/explosion). Also log
 * far [cull] when they leave the list off-screen.
 *
 * Level + godmode ON. Sit in the sine-chain; solos OK too.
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
#define GOZ_TYPE_ENEMY  0x11
#define GOZ_MAX_LINES 220
#define GOZ_MAX_TRACK 32
#define GOZ_NEAR 48 /* |dx| and |dy| threshold vs player for “near” */

static FILE* s_log = NULL;
static int s_log_cleared = 0;
static int s_lines = 0;
static bool s_godmode = false;
static u8 s_last_stage = 0xFF;
static u16 s_player_addr = 0;
static int s_need_player = 1;

typedef struct {
    u16 addr;
    u8 type;
    u8 alive; /* in pool walk this frame as any type at this addr interest */
    u16 x, y;
    u8 was_enemy;
} Track;

static Track s_tr[GOZ_MAX_TRACK];
static int s_tr_n = 0;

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
        "==== GOZ exhaust kill ($11 type change near player) ====\n"
        "Godmode ON. Sit still in chain; watch [kill] vs [cull].\n"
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

static int is_known_stage(u8 s)
{
    return (s == 0x00 || s == 0x04);
}

static void patch_game(Memory* m)
{
    wb(m, 0x2381, 0x18);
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
    s_tr_n = 0;
    memset(s_tr, 0, sizeof(s_tr));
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

static int tr_find(u16 addr)
{
    for (int i = 0; i < s_tr_n; i++)
    {
        if (s_tr[i].addr == addr)
            return i;
    }
    return -1;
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

static void scan_pool(Memory* m)
{
    if (!s_player_addr)
        return;

    u16 px = rw(m, (u16)(s_player_addr + 7));
    u16 py = rw(m, (u16)(s_player_addr + 9));

    u8 seen[GOZ_MAX_TRACK];
    memset(seen, 0, sizeof(seen));

    u16 p = GOZ_POOL_BASE;
    for (int hops = 0; hops < 80; hops++)
    {
        if (!in_pool(p))
            break;
        u8 t = rb(m, (u16)(p + 2));
        if (t == 0xFF)
            break;

        u16 x = rw(m, (u16)(p + 7));
        u16 y = rw(m, (u16)(p + 9));
        int dx = (int)(short)(u16)(x - px);
        int dy = (int)(short)(u16)(y - py);
        /* Avoid name `near` — Windows headers macro it away. */
        int is_near = (dx > -GOZ_NEAR && dx < GOZ_NEAR
            && dy > -GOZ_NEAR && dy < GOZ_NEAR);

        /* Track enemies and anything that was an enemy at this addr */
        int i = tr_find(p);
        if (t == GOZ_TYPE_ENEMY || (i >= 0 && s_tr[i].was_enemy))
        {
            if (i < 0 && s_tr_n < GOZ_MAX_TRACK)
            {
                i = s_tr_n++;
                s_tr[i].addr = p;
                s_tr[i].type = 0;
                s_tr[i].was_enemy = 0;
                char buf[128];
                snprintf(buf, sizeof(buf),
                    "enemy@%04X xy=%04X,%04X vs p=%04X,%04X d=%+d,%+d",
                    (unsigned)p, (unsigned)x, (unsigned)y,
                    (unsigned)px, (unsigned)py, dx, dy);
                emit("spawn", buf);
            }
            if (i >= 0)
            {
                seen[i] = 1;
                if (t == GOZ_TYPE_ENEMY)
                    s_tr[i].was_enemy = 1;

                if (s_tr[i].was_enemy && s_tr[i].type == GOZ_TYPE_ENEMY
                    && t != GOZ_TYPE_ENEMY)
                {
                    char buf[160];
                    snprintf(buf, sizeof(buf),
                        "enemy@%04X $11->t%02X xy=%04X,%04X vs p=%04X,%04X "
                        "d=%+d,%+d %s",
                        (unsigned)p, (unsigned)t,
                        (unsigned)x, (unsigned)y,
                        (unsigned)px, (unsigned)py, dx, dy,
                        is_near ? "NEAR" : "far");
                    emit("kill", buf);
                }

                s_tr[i].type = t;
                s_tr[i].x = x;
                s_tr[i].y = y;
                s_tr[i].alive = 1;
            }
        }

        /* Also note non-enemy close to player once (exhaust/shield types) */
        if (is_near && t != GOZ_TYPE_PLAYER && t != GOZ_TYPE_ENEMY && t != 0
            && s_lines < GOZ_MAX_LINES)
        {
            static u16 s_near_note[16];
            static u8 s_near_t[16];
            static int s_near_n = 0;
            int noted = 0;
            for (int k = 0; k < s_near_n; k++)
            {
                if (s_near_note[k] == p && s_near_t[k] == t)
                {
                    noted = 1;
                    break;
                }
            }
            if (!noted && s_near_n < 16)
            {
                s_near_note[s_near_n] = p;
                s_near_t[s_near_n] = t;
                s_near_n++;
                char buf[128];
                snprintf(buf, sizeof(buf),
                    "obj@%04X t%02X xy=%04X,%04X d=%+d,%+d",
                    (unsigned)p, (unsigned)t, (unsigned)x, (unsigned)y,
                    dx, dy);
                emit("near", buf);
            }
        }

        u16 next = rw(m, (u16)(p + 3));
        if (next == p || next == 0)
            break;
        p = next;
    }

    for (int i = 0; i < s_tr_n; i++)
    {
        if (!s_tr[i].alive || seen[i])
        {
            s_tr[i].alive = seen[i];
            continue;
        }
        /* Left the list entirely */
        if (s_tr[i].was_enemy)
        {
            int dx = (int)(short)(u16)(s_tr[i].x - px);
            int dy = (int)(short)(u16)(s_tr[i].y - py);
            int is_near = (dx > -GOZ_NEAR && dx < GOZ_NEAR
                && dy > -GOZ_NEAR && dy < GOZ_NEAR);
            char buf[160];
            snprintf(buf, sizeof(buf),
                "enemy@%04X last t%02X xy=%04X,%04X vs p=%04X,%04X d=%+d,%+d %s",
                (unsigned)s_tr[i].addr, (unsigned)s_tr[i].type,
                (unsigned)s_tr[i].x, (unsigned)s_tr[i].y,
                (unsigned)px, (unsigned)py, dx, dy,
                is_near ? "NEAR" : "far");
            emit(is_near ? "killGone" : "cull", buf);
        }
        s_tr[i].alive = 0;
        s_tr[i].was_enemy = 0;
    }
}

bool goz_debug_hook(M6502* cpu, Memory* memory, u16 pc)
{
    if (!cpu || !memory)
        return false;

    patch_game(memory);
    s_godmode = true;

    if (pc == 0x0804)
    {
        s_player_addr = 0;
        s_need_player = 1;
        s_tr_n = 0;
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
        s_tr_n = 0;
    }

    if (s_need_player)
        ensure_player(memory);

    if (stage != 0x04)
        return false;

    if (pc == 0x2E21)
        scan_pool(memory);

    return false;
}
