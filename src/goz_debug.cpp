/*
 * GOZ debug — BASE sprite compare + FUN_1FFF laser/hit probe
 * ===========================================================
 * Goal: capture enough guest state to compare Gear vs goz_pc movement
 * and laser hits without drowning the log.
 *
 * Cadence (Lynx ~60Hz):
 *   Snap every GOZ_SNAP_PERIOD frames (~0.5s): pool summary + compact
 *   rows for types of interest (01/08/2D/5F/66/7C).
 *   Events always (rate-capped where noted): load_stage, stage change,
 *   1FFF HIT, 1FFF EC-offscreen (sample), laser-band activity (sample).
 *
 * Only arms detail while $2F==$04 (BASE). Other stages: stage lines only.
 *
 * Log: B:\goz_base_compare_log.txt
 *
 * Rebuild GearLynx Debug, load dock/BASE, godmode OK, play; send log.
 */

#include "goz_debug.h"
#include "m6502.h"
#include "memory.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#define GOZ_LOG_PATH "B:\\goz_base_compare_log.txt"
#define GOZ_POOL_BASE 0x4450
#define GOZ_POOL_END  0x62C8
#define GOZ_MAX_LINES 12000
#define GOZ_SNAP_PERIOD 30 /* ~0.5s @ 60Hz */
#define GOZ_DETAIL_CAP 28 /* max object rows per snap */
#define GOZ_1FFF_MISS_SAMPLE 40 /* log 1 of N non-hit exits */

static FILE* s_log = NULL;
static int s_log_cleared = 0;
static int s_lines = 0;
static bool s_godmode = false;
static Memory* s_mem = NULL;
static int s_tick_i = 0;
static int s_snap_i = 0;
static u8 s_last_stage = 0xFF;

/* $1FFF call context */
static int s_1fff_calls = 0;
static int s_1fff_hits = 0;
static int s_1fff_ec = 0;
static u16 s_1fff_obj = 0;
static u8 s_1fff_type = 0;
static int s_1fff_pending = 0;

static FILE* goz_log(void)
{
	if(s_log)
		return s_log;
	if(!s_log_cleared) {
		FILE* wipe = fopen(GOZ_LOG_PATH, "w");
		if(wipe)
			fclose(wipe);
		s_log_cleared = 1;
	}
	s_log = fopen(GOZ_LOG_PATH, "a");
	if(!s_log)
		return NULL;
	fprintf(s_log,
		"==== GOZ BASE compare (sprites + $1FFF) ====\n"
		"snap ~0.5s: types 01/08/2D/5F/66/7C + counts\n"
		"events: load_stage, stage, 1fff HIT / EC / sample miss\n"
		"fields: @addr t= xx xy=HHHH,VVVV mode=MMMM f0 s1f ai\n"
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

static int log_ok(void) { return s_lines < GOZ_MAX_LINES; }

static void logf(FILE* f, const char* fmt, ...)
{
	va_list ap;
	if(!f || !log_ok())
		return;
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fflush(f);
	s_lines++;
}

static void patch_game(Memory* m)
{
	if(s_godmode)
		wb(m, 0x2381, 0x18);
	else
		wb(m, 0x2381, 0x38);
}

bool goz_godmode_get(void) { return s_godmode; }
void goz_godmode_set(bool enabled) { s_godmode = enabled; }
void goz_godmode_toggle(void) { s_godmode = !s_godmode; }

void goz_debug_notify_state_load(void)
{
	FILE* f = goz_log();
	if(f) {
		fprintf(f, "\n[state_load] stage=$%02X\n",
			(unsigned)(s_mem ? rb(s_mem, 0x002F) : 0xFF));
		fflush(f);
	}
	s_lines = 0;
	s_tick_i = 0;
	s_snap_i = 0;
	s_last_stage = 0xFF;
	s_1fff_calls = 0;
	s_1fff_hits = 0;
	s_1fff_ec = 0;
	s_1fff_pending = 0;
}

static u8 cpu_a(M6502* cpu)
{
	return cpu ? cpu->GetState()->A.GetValue() : 0;
}
static u8 cpu_x(M6502* cpu)
{
	return cpu ? cpu->GetState()->X.GetValue() : 0;
}
static u8 cpu_y(M6502* cpu)
{
	return cpu ? cpu->GetState()->Y.GetValue() : 0;
}

static int type_interesting(u8 t)
{
	return t == 0x01 || t == 0x08 || t == 0x2D || t == 0x5F ||
		t == 0x66 || t == 0x7C || t == 0x05 || t == 0x0B;
}

/* Type-table slot $4314+2*t -> record; record+2 = AI vector. */
static u16 type_ai(Memory* m, u8 t)
{
	u16 slot = (u16)(0x4314 + ((u16)t << 1));
	u16 rec = rw(m, slot);
	if(rec == 0 || (rec >> 8) == 0)
		return 0;
	return rw(m, (u16)(rec + 2));
}

static u16 find_player(Memory* m)
{
	u16 p = GOZ_POOL_BASE;
	int guard;
	for(guard = 0; guard < 256; guard++) {
		u16 nxt;
		if(p < GOZ_POOL_BASE || p >= GOZ_POOL_END)
			break;
		if(rb(m, (u16)(p + 4)) == 0xFF)
			break;
		if(rb(m, (u16)(p + 2)) == 0xFF)
			break;
		if(rb(m, (u16)(p + 2)) == 0x01)
			return p;
		nxt = rw(m, (u16)(p + 3));
		if(nxt == 0 || nxt == p)
			break;
		p = nxt;
	}
	return 0;
}

static void snap_pool(Memory* m, FILE* f)
{
	u16 p = GOZ_POOL_BASE;
	u16 pl;
	int guard;
	int live = 0;
	int n01 = 0, n08 = 0, n2d = 0, n5f = 0, n66 = 0, n7c = 0;
	int n05 = 0, n0b = 0, nother = 0;
	int detail = 0;
	u8 cam = rb(m, 0x00C8);
	u8 st = rb(m, 0x002F);

	/* First pass: counts only */
	p = GOZ_POOL_BASE;
	for(guard = 0; guard < 256; guard++) {
		u8 t;
		u16 nxt;
		if(p < GOZ_POOL_BASE || p >= GOZ_POOL_END)
			break;
		if(rb(m, (u16)(p + 4)) == 0xFF)
			break;
		t = rb(m, (u16)(p + 2));
		if(t == 0xFF)
			break;
		live++;
		if(t == 0x01) n01++;
		else if(t == 0x08) n08++;
		else if(t == 0x2D) n2d++;
		else if(t == 0x5F) n5f++;
		else if(t == 0x66) n66++;
		else if(t == 0x7C) n7c++;
		else if(t == 0x05) n05++;
		else if(t == 0x0B) n0b++;
		else nother++;
		nxt = rw(m, (u16)(p + 3));
		if(nxt == 0 || nxt == p)
			break;
		if(nxt < GOZ_POOL_BASE || nxt >= GOZ_POOL_END)
			break;
		p = nxt;
	}

	pl = find_player(m);
	s_snap_i++;
	logf(f,
		"[snap %d tick=%d] $2F=%02X live=%d cam=$%02X $68=%02X $67=%02X "
		"$6A=%02X $E6=%04X 1fff={c=%d h=%d ec=%d}\n",
		s_snap_i, s_tick_i, (unsigned)st, live, (unsigned)cam,
		(unsigned)rb(m, 0x0068), (unsigned)rb(m, 0x0067),
		(unsigned)rb(m, 0x006A), (unsigned)rw(m, 0x00E6),
		s_1fff_calls, s_1fff_hits, s_1fff_ec);
	logf(f,
		"  counts 01=%d 08=%d 2D=%d 5F=%d 66=%d 7C=%d 05=%d 0B=%d other=%d\n",
		n01, n08, n2d, n5f, n66, n7c, n05, n0b, nother);
	if(pl) {
		logf(f, "  player@%04X xy=%04X,%04X mode=%04X f0=%02X +1F=%02X\n",
			(unsigned)pl,
			(unsigned)rw(m, (u16)(pl + 7)),
			(unsigned)rw(m, (u16)(pl + 9)),
			(unsigned)rw(m, (u16)(pl + 5)),
			(unsigned)rb(m, pl),
			(unsigned)rb(m, (u16)(pl + 0x1F)));
	}

	/* Second pass: detail rows (interesting types, capped) */
	p = GOZ_POOL_BASE;
	for(guard = 0; guard < 256 && detail < GOZ_DETAIL_CAP; guard++) {
		u8 t;
		u16 nxt;
		u16 ai;
		if(p < GOZ_POOL_BASE || p >= GOZ_POOL_END)
			break;
		if(rb(m, (u16)(p + 4)) == 0xFF)
			break;
		t = rb(m, (u16)(p + 2));
		if(t == 0xFF)
			break;
		if(type_interesting(t) && t != 0x01) {
			ai = type_ai(m, t);
			logf(f,
				"  @%04X t=%02X xy=%04X,%04X mode=%04X f0=%02X f1=%02X "
				"hs=%02X%02X vs=%02X%02X e=%02X%02X%02X%02X +1F=%02X "
				"+20=%02X ai=%04X\n",
				(unsigned)p, (unsigned)t,
				(unsigned)rw(m, (u16)(p + 7)),
				(unsigned)rw(m, (u16)(p + 9)),
				(unsigned)rw(m, (u16)(p + 5)),
				(unsigned)rb(m, p),
				(unsigned)rb(m, (u16)(p + 1)),
				(unsigned)rb(m, (u16)(p + 0x0C)),
				(unsigned)rb(m, (u16)(p + 0x0B)),
				(unsigned)rb(m, (u16)(p + 0x0E)),
				(unsigned)rb(m, (u16)(p + 0x0D)),
				(unsigned)rb(m, (u16)(p + 0x1B)),
				(unsigned)rb(m, (u16)(p + 0x1C)),
				(unsigned)rb(m, (u16)(p + 0x1D)),
				(unsigned)rb(m, (u16)(p + 0x1E)),
				(unsigned)rb(m, (u16)(p + 0x1F)),
				(unsigned)rb(m, (u16)(p + 0x20)),
				(unsigned)ai);
			detail++;
		}
		nxt = rw(m, (u16)(p + 3));
		if(nxt == 0 || nxt == p)
			break;
		if(nxt < GOZ_POOL_BASE || nxt >= GOZ_POOL_END)
			break;
		p = nxt;
	}
	if(detail >= GOZ_DETAIL_CAP)
		logf(f, "  ... detail capped at %d\n", GOZ_DETAIL_CAP);
}

bool goz_debug_hook(M6502* cpu, Memory* memory, u16 pc)
{
	FILE* f;
	u8 stage;

	s_mem = memory;
	if(!memory)
		return false;

	patch_game(memory);
	stage = rb(memory, 0x002F);

	if(stage != s_last_stage && s_last_stage != 0xFF) {
		f = goz_log();
		if(f)
			logf(f, "[stage] $2F %02X -> %02X\n",
				(unsigned)s_last_stage, (unsigned)stage);
	}
	if(s_last_stage == 0xFF || stage != s_last_stage)
		s_last_stage = stage;

	/* --- load_stage --- */
	if(pc == 0x07C3) {
		f = goz_log();
		if(f)
			logf(f, "[load_stage] $2F=%02X A=%02X X=%02X Y=%02X\n",
				(unsigned)stage,
				(unsigned)cpu_a(cpu), (unsigned)cpu_x(cpu),
				(unsigned)cpu_y(cpu));
		return false;
	}

	/* --- FUN_1FFF entry --- */
	if(pc == 0x1FFF) {
		s_1fff_calls++;
		s_1fff_obj = rw(memory, 0x003D);
		s_1fff_type = 0;
		if(s_1fff_obj >= GOZ_POOL_BASE && s_1fff_obj < GOZ_POOL_END)
			s_1fff_type = rb(memory, (u16)(s_1fff_obj + 2));
		s_1fff_pending = 1;
		return false;
	}

	/* --- after 11A3: EC!=0 -> CLC RTS at $200E/$200F --- */
	if(pc == 0x200F && s_1fff_pending) {
		s_1fff_ec++;
		s_1fff_pending = 0;
		/* sample EC misses (enemy off collision screen in $9D space) */
		if((s_1fff_ec % 8) == 1) {
			f = goz_log();
			if(f && stage == 0x04)
				logf(f,
					"[1fff EC] #%d $3D=%04X t=%02X $EC=1 "
					"xy=%04X,%04X $68=%02X\n",
					s_1fff_ec, (unsigned)s_1fff_obj,
					(unsigned)s_1fff_type,
					(unsigned)rw(memory, (u16)(s_1fff_obj + 7)),
					(unsigned)rw(memory, (u16)(s_1fff_obj + 9)),
					(unsigned)rb(memory, 0x0068));
		}
		return false;
	}

	/* --- laser path @$2010 (EC clear): extents in $E8..$EB --- */
	if(pc == 0x2010 && s_1fff_pending) {
		/* sample when B held (laser) */
		if(stage == 0x04 && (rb(memory, 0x0068) & 3) == 1 &&
			(s_1fff_calls % 24) == 0) {
			u16 pl = rw(memory, 0x003F);
			u8 py = 0;
			if(pl >= GOZ_POOL_BASE && pl < GOZ_POOL_END)
				py = (u8)(rb(memory, (u16)(pl + 9)) - 0x9D);
			f = goz_log();
			if(f)
				logf(f,
					"[1fff laser?] $3D=%04X t=%02X E8..EB=%02X %02X %02X %02X "
					"py'=%02X $E6=%04X $6B=%02X $52=%04X xy=%04X,%04X\n",
					(unsigned)s_1fff_obj, (unsigned)s_1fff_type,
					(unsigned)rb(memory, 0x00E8),
					(unsigned)rb(memory, 0x00E9),
					(unsigned)rb(memory, 0x00EA),
					(unsigned)rb(memory, 0x00EB),
					(unsigned)py,
					(unsigned)rw(memory, 0x00E6),
					(unsigned)rb(memory, 0x006B),
					(unsigned)rw(memory, 0x0052),
					(unsigned)rw(memory, (u16)(s_1fff_obj + 7)),
					(unsigned)rw(memory, (u16)(s_1fff_obj + 9)));
		}
		return false;
	}

	/* --- STA $6A,#$02 laser lock @$206D --- */
	if(pc == 0x206D && s_1fff_pending) {
		f = goz_log();
		if(f && stage == 0x04)
			logf(f,
				"[1fff LASER_LOCK] $3D=%04X t=%02X -> $6A=2 $E6=%04X "
				"E8..EB=%02X %02X %02X %02X xy=%04X,%04X\n",
				(unsigned)s_1fff_obj, (unsigned)s_1fff_type,
				(unsigned)rw(memory, 0x00E6),
				(unsigned)rb(memory, 0x00E8),
				(unsigned)rb(memory, 0x00E9),
				(unsigned)rb(memory, 0x00EA),
				(unsigned)rb(memory, 0x00EB),
				(unsigned)rw(memory, (u16)(s_1fff_obj + 7)),
				(unsigned)rw(memory, (u16)(s_1fff_obj + 9)));
		return false;
	}

	/* --- HIT exits: SEC RTS @$210B (shot path) / @$2119 ($6A!=0) --- */
	if((pc == 0x210B || pc == 0x2119) && s_1fff_pending) {
		u8 a6 = rb(memory, 0x006A);
		if(a6 != 0 || pc == 0x210B) {
			s_1fff_hits++;
			s_1fff_pending = 0;
			f = goz_log();
			if(f && stage == 0x04)
				logf(f,
					"[1fff HIT] #%d $3D=%04X t=%02X $6A=%02X $68=%02X "
					"xy=%04X,%04X $21=%04X pc=%04X\n",
					s_1fff_hits, (unsigned)s_1fff_obj,
					(unsigned)s_1fff_type, (unsigned)a6,
					(unsigned)rb(memory, 0x0068),
					(unsigned)rw(memory, (u16)(s_1fff_obj + 7)),
					(unsigned)rw(memory, (u16)(s_1fff_obj + 9)),
					(unsigned)rw(memory, 0x0021),
					(unsigned)pc);
		}
		return false;
	}

	/* --- CLC RTS miss @$211B --- */
	if(pc == 0x211B && s_1fff_pending) {
		s_1fff_pending = 0;
		if(stage == 0x04 && (s_1fff_calls % GOZ_1FFF_MISS_SAMPLE) == 0) {
			f = goz_log();
			if(f)
				logf(f,
					"[1fff miss] sample call#%d $3D=%04X t=%02X $6A=%02X "
					"$68=%02X xy=%04X,%04X\n",
					s_1fff_calls, (unsigned)s_1fff_obj,
					(unsigned)s_1fff_type,
					(unsigned)rb(memory, 0x006A),
					(unsigned)rb(memory, 0x0068),
					(unsigned)rw(memory, (u16)(s_1fff_obj + 7)),
					(unsigned)rw(memory, (u16)(s_1fff_obj + 9)));
		}
		return false;
	}

	/* --- frame tick: periodic snap on BASE --- */
	if(pc == 0x2E21) {
		s_tick_i++;
		if(stage == 0x04 && (s_tick_i % GOZ_SNAP_PERIOD) == 0) {
			f = goz_log();
			if(f)
				snap_pool(memory, f);
		}
	}

	return false;
}
