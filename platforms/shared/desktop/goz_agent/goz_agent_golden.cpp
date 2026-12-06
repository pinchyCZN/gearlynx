/*
 * OURS. GOLDEN input=FILE out=FILE [ticks=N] [max=FRAMES]: replays a
 * goz_sync recording from where Gearlynx stands - the driver,
 * tools/goz_golden.py, has done the STATE load and the cheats - and
 * writes every tick's RAM to out, as goz_sync run would see it after
 * each STEP ticks=1. The file format is in goz_golden.py's header.
 *
 * Each tick holds input.txt's keys, runs to the next arrival at the tick
 * pc as STEP does, zeroes every frame buffer seen so far in a copy of
 * RAM, and stores that copy XORed with the previous one, raw
 * deflated. It also logs the reads the port cannot reproduce, because
 * they hang on the sound engine's timing: the A of every $1FAF return
 * (the PRNG, RTS $1FC0) and the carry of every $1CAD return (the voice
 * request, RTS $1CB1 and $1CC1).
 *
 * Landmine: the game draws into two buffers in turn and at the tick pc
 * VIDBAS and DISPADR name the same one, so zeroing only this tick's
 * bases leaves last tick's picture in the other, a 13 KB change every
 * tick. DISPADR is Mikey's state: the register at $FD94 reads back $FF.
 *
 * The verb runs a slice of ticks per emu_update (AGENT_LATER), so STATUS
 * and CANCEL answer while it records. A tick that does not reach the
 * tick pc in max frames (a death, dock or portal) ends the recording.
 */
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <vector>

#include "goz_agent.h"
#include "miniz.h"

#define GOLDEN_VERSION 1
#define FB_BYTES       8160
#define SLICE_MS       100
#define RNG_RTS        0x1FC0
#define VOICE_RTS_MUTE 0x1CB1
#define VOICE_RTS      0x1CC1

static const u8 k_magic[8] = { 'G', 'O', 'Z', 'G', 'O', 'L', 'D', '1' };

struct KeyStep
{
	long tick;
	u32  keys;
};

int g_goz_golden_on = 0;

static GearlynxCore*        s_core;
static FILE*                s_out;
static std::string          s_path;
static std::vector<KeyStep> s_steps;
static size_t               s_step_at;
static u32                  s_keys;
static long                 s_ticks;
static long                 s_done;
static long                 s_max;
static u8                   s_prev[0x10000];
static u8                   s_cur[0x10000];
static std::vector<u8>      s_rng;
static std::vector<u8>      s_carry;
static std::vector<u16>     s_fb;
static u64                  s_bytes;
static u64                  s_frames;
static u64                  s_rng_total;
static u64                  s_carry_total;
static ULONGLONG            s_t0;

static u32 fnv1a(const u8* p, size_t n)
{
	u32 h = 2166136261u;

	for (size_t i = 0; i < n; i++) {
		h = (h ^ p[i]) * 16777619u;
	}
	return h;
}

static void put16(std::vector<u8>& b, u32 v)
{
	b.push_back((u8)v);
	b.push_back((u8)(v >> 8));
}

static void put32(std::vector<u8>& b, u32 v)
{
	put16(b, v & 0xFFFF);
	put16(b, v >> 16);
}

static bool read_input(const std::string& path, AgentReply& r)
{
	FILE* f = fopen(path.c_str(), "r");
	char  text[256];
	int   n = 0;

	if (!f) {
		r.err("GOLDEN cannot read %s", path.c_str());
		return false;
	}
	s_steps.clear();
	s_ticks = -1;
	while (fgets(text, sizeof text, f)) {
		char  word[128];
		long  t;
		char* hash = strchr(text, '#');
		n++;
		if (hash) {
			*hash = 0;
		}
		if (sscanf(text, "%ld %127s", &t, word) != 2) {
			continue;
		}
		if (strcmp(word, "end") == 0) {
			s_ticks = t;
			continue;
		}
		KeyStep st;
		st.tick = t;
		if (!agent_keys_parse(word, &st.keys)) {
			fclose(f);
			r.err("GOLDEN %s:%d bad keys %s", path.c_str(), n, word);
			return false;
		}
		s_steps.push_back(st);
	}
	fclose(f);
	return true;
}

static void finish(AgentReply& r, const char* stop)
{
	u8 n[4] = { (u8)s_done, (u8)(s_done >> 8), (u8)(s_done >> 16), (u8)(s_done >> 24) };
	bool ok = fseek(s_out, 12, SEEK_SET) == 0 && fwrite(n, 1, 4, s_out) == 4;

	ok = fclose(s_out) == 0 && ok;
	s_out = NULL;
	g_goz_golden_on = 0;
	if (!ok) {
		r.err("GOLDEN cannot write %s", s_path.c_str());
		return;
	}
	r.ok("GOLDEN ticks=%ld frames=%llu bytes=%llu rng=%llu carry=%llu ms=%llu stop=%s", s_done,
		 (unsigned long long)s_frames, (unsigned long long)s_bytes, (unsigned long long)s_rng_total,
		 (unsigned long long)s_carry_total, (unsigned long long)(GetTickCount64() - s_t0), stop);
}

bool agent_golden_start(const char* line, GearlynxCore* core, AgentReply& r)
{
	std::string in, out;
	long        n;
	std::vector<u8> head;

	if (!agent_arg(line, "input", &in) || !agent_arg(line, "out", &out)) {
		r.err("GOLDEN input=FILE out=FILE [ticks=N] [max=frames per tick, default 120]");
		return false;
	}
	if (!read_input(in, r)) {
		return false;
	}
	if (agent_arg_num(line, "ticks", &n)) {
		s_ticks = n;
	}
	if (s_ticks < 1) {
		r.err("GOLDEN %s has no end line - give ticks=", in.c_str());
		return false;
	}
	s_max = 120;
	agent_arg_num(line, "max", &s_max);
	s_out = fopen(out.c_str(), "wb");
	if (!s_out) {
		r.err("GOLDEN cannot write %s", out.c_str());
		return false;
	}
	s_core = core;
	s_path = out;
	memcpy(s_prev, core->GetMemory()->GetRAM(), sizeof s_prev);
	head.insert(head.end(), k_magic, k_magic + 8);
	put32(head, GOLDEN_VERSION);
	put32(head, 0);
	put32(head, 0);
	put32(head, fnv1a(s_prev, sizeof s_prev));
	s_bytes = fwrite(head.data(), 1, head.size(), s_out);
	s_step_at = 0;
	s_keys = 0;
	s_done = 0;
	s_frames = s_rng_total = s_carry_total = 0;
	s_rng.clear();
	s_carry.clear();
	s_fb.clear();
	s_t0 = GetTickCount64();
	return true;
}

static u16 word_at(Memory* m, u16 a)
{
	return (u16)(m->Read<true>(a) | (m->Read<true>((u16)(a + 1)) << 8));
}

/* OURS. One tick: run it, then append its record. false = no tick boundary. */
static bool record_tick(void)
{
	Memory*         m = s_core->GetMemory();
	std::vector<u8> rec;
	u8              fcb0, fcb1;
	bool            reached;
	int             frames;
	size_t          zlen = 0;

	while (s_step_at < s_steps.size() && s_steps[s_step_at].tick <= s_done) {
		s_keys = s_steps[s_step_at++].keys;
	}
	agent_keys_hold(s_keys, &fcb0, &fcb1);
	s_rng.clear();
	s_carry.clear();
	g_goz_golden_on = 1;
	frames = agent_run_tick(s_max, &reached);
	g_goz_golden_on = 0;
	s_frames += frames;
	if (!reached) {
		return false;
	}
	u16 vid = word_at(m, 0xFC08);
	u16 disp = s_core->GetMikey()->GetState()->DISPADR.value;
	memcpy(s_cur, m->GetRAM(), sizeof s_cur);
	for (int k = 0; k < 2; k++) {
		u16 base = k ? disp : vid;
		bool seen = false;
		for (size_t i = 0; i < s_fb.size(); i++) {
			seen = seen || s_fb[i] == base;
		}
		if (!seen) {
			s_fb.push_back(base);
		}
	}
	for (size_t i = 0; i < s_fb.size(); i++) {
		for (u32 a = s_fb[i]; a < 0x10000 && a < (u32)s_fb[i] + FB_BYTES; a++) {
			s_cur[a] = 0;
		}
	}
	for (u32 a = 0; a < 0x10000; a++) {
		s_prev[a] ^= s_cur[a];
	}
	void* z = tdefl_compress_mem_to_heap(s_prev, sizeof s_prev, &zlen,
		tdefl_create_comp_flags_from_zip_params(6, -MZ_DEFAULT_WINDOW_BITS, MZ_DEFAULT_STRATEGY));
	memcpy(s_prev, s_cur, sizeof s_prev);
	rec.push_back(fcb0);
	rec.push_back(fcb1);
	put16(rec, (u32)frames);
	put16(rec, vid);
	put16(rec, disp);
	put16(rec, (u32)s_rng.size());
	rec.insert(rec.end(), s_rng.begin(), s_rng.end());
	put16(rec, (u32)s_carry.size());
	for (size_t i = 0; i < s_carry.size(); i += 8) {
		u8 b = 0;
		for (size_t k = 0; k < 8 && i + k < s_carry.size(); k++) {
			b |= (u8)(s_carry[i + k] << k);
		}
		rec.push_back(b);
	}
	put32(rec, (u32)zlen);
	s_rng_total += s_rng.size();
	s_carry_total += s_carry.size();
	bool ok = z != NULL && fwrite(rec.data(), 1, rec.size(), s_out) == rec.size()
		&& fwrite(z, 1, zlen, s_out) == zlen;
	mz_free(z);
	s_bytes += rec.size() + zlen;
	s_done++;
	return ok;
}

int agent_golden_poll(AgentReply& r)
{
	ULONGLONG until = GetTickCount64() + SLICE_MS;

	while (s_done < s_ticks) {
		if (agent_cancelled()) {
			finish(r, "cancel");
			return AGENT_DONE;
		}
		long before = s_done;
		if (!record_tick()) {
			finish(r, s_done == before ? "no-tick" : "write");
			return AGENT_DONE;
		}
		if (GetTickCount64() >= until) {
			return AGENT_LATER;
		}
	}
	finish(r, "done");
	return AGENT_DONE;
}

void agent_golden_on_exec(M6502* cpu, u16 pc)
{
	M6502::M6502_State* st;

	if (pc != RNG_RTS && pc != VOICE_RTS && pc != VOICE_RTS_MUTE) {
		return;
	}
	st = cpu->GetState();
	if (pc == RNG_RTS) {
		s_rng.push_back(st->A.GetValue());
	} else {
		s_carry.push_back(st->P.GetValue() & 1);
	}
}
