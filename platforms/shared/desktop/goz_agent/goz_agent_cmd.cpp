/*
 * OURS. The agent's verbs; tools/README-agent.txt is the reference.
 *
 * FRAME is frames completed since the last RESET, STATE load or LOAD,
 * so a frame number means the same thing here as in the port. Every
 * address and value is hex ($ or 0x optional); counts are decimal.
 *
 * A verb that needs the debugger - anything that runs, stops or breaks -
 * switches Gearlynx into debug mode first, which holds the emulator
 * until told to run. STEP and RUN_TO run their frames inside the verb
 * (emu_debug_run_frames): no audio, no wall clock, deterministic.
 *
 * GEARLYNX RANDOMISES A RESET - RAM, the CPU registers, two timers'
 * phase - from rand(), seeded from the clock, and rand() is drawn again
 * at run time without being part of a save state. RESET, LOAD and STATE
 * load reseed it with AGENT_SEED, so the same verbs give the same run.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <windows.h>
#include <vector>

#include "goz_agent.h"
#include "goz_debug.h"
#include "../../../../../goz_pc/goz_report.h"
#include "../emu.h"
#include "../config.h"
#include "../application.h"
#include "../gui_actions.h"
#include "../mcp/mcp_debug_adapter.h"

#define SCREEN_BYTES 8160
#define STEPI_MAX    1000
#define AGENT_SEED   0x474f5a

static GearlynxCore* s_core;
static DebugAdapter* s_adapter;

enum { LATER_NONE, LATER_IDLE, LATER_STEPI, LATER_WAIT, LATER_GOLDEN };
static int       s_later;
static int       s_later_left;
static bool      s_last_hit; /* agent_run_tick: emu_debug_run_frames stopped on a hit */
static ULONGLONG s_later_until;

/* fcb0/fcb1: the key's bit in $FCB0 (JOYSTICK) and $FCB1 (SWITCHES) */
static const struct { const char* name; GLYNX_Keys key; u8 fcb0, fcb1; } k_keys[] = {
	{ "up", GLYNX_KEY_UP, 0x40, 0 }, { "down", GLYNX_KEY_DOWN, 0x80, 0 },
	{ "left", GLYNX_KEY_LEFT, 0x10, 0 }, { "right", GLYNX_KEY_RIGHT, 0x20, 0 },
	{ "a", GLYNX_KEY_A, 0x01, 0 }, { "b", GLYNX_KEY_B, 0x02, 0 },
	{ "opt1", GLYNX_KEY_OPTION1, 0x08, 0 }, { "opt2", GLYNX_KEY_OPTION2, 0x04, 0 },
	{ "pause", GLYNX_KEY_PAUSE, 0, 0x01 },
};
#define KEY_COUNT ((int)(sizeof k_keys / sizeof k_keys[0]))

struct ScriptStep
{
	long frame;
	u32  keys;
};

static u32                     s_held;
static std::vector<ScriptStep> s_script;
static size_t                  s_script_at;
static long                    s_script_frame;
static bool                    s_script_on;

void agent_cmd_init(GearlynxCore* core)
{
	s_core = core;
	s_adapter = new DebugAdapter(core);
}

static u16 pc(void)
{
	return s_core->GetM6502()->GetState()->PC.GetValue();
}

static unsigned long long frame(void)
{
	return (unsigned long long)emu_frame_counter;
}

static void ensure_debug(void)
{
	if (!config_debug.debug) {
		config_debug.debug = true;
		emu_debug_command = Debug_Command_None;
	}
}

static bool need_rom(AgentReply& r)
{
	if (emu_is_empty()) {
		r.err("no ROM loaded");
		return false;
	}
	return true;
}

static bool need_idle(AgentReply& r)
{
	ensure_debug();
	if (!emu_is_debug_idle()) {
		r.err("running - PAUSE first");
		return false;
	}
	return true;
}

/* ---- input -------------------------------------------------------- */

static bool parse_keys(const std::string& text, u32* out)
{
	size_t start = 0;

	*out = 0;
	if (text.empty() || text == "-" || _stricmp(text.c_str(), "none") == 0) {
		return true;
	}
	while (start <= text.size()) {
		size_t comma = text.find(',', start);
		std::string t = text.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
		int k;
		for (k = 0; k < KEY_COUNT; k++) {
			if (_stricmp(t.c_str(), k_keys[k].name) == 0) {
				break;
			}
		}
		if (k == KEY_COUNT) {
			return false;
		}
		*out |= 1u << k;
		if (comma == std::string::npos) {
			break;
		}
		start = comma + 1;
	}
	return true;
}

static std::string key_names(u32 keys)
{
	std::string s;

	for (int k = 0; k < KEY_COUNT; k++) {
		if (keys & (1u << k)) {
			s += (s.empty() ? "" : ",") + std::string(k_keys[k].name);
		}
	}
	return s.empty() ? "-" : s;
}

static void hold(u32 keys)
{
	for (int k = 0; k < KEY_COUNT; k++) {
		u32 bit = 1u << k;
		if ((keys & bit) && !(s_held & bit)) {
			emu_key_pressed(k_keys[k].key);
		} else if (!(keys & bit) && (s_held & bit)) {
			emu_key_released(k_keys[k].key);
		}
	}
	s_held = keys;
}

/* OURS. Ahead of each frame STEP or RUN_TO runs: CANCEL, then the script. */
static bool before_frame(void)
{
	if (agent_cancelled()) {
		return false;
	}
	if (s_script_on) {
		while (s_script_at < s_script.size() && s_script[s_script_at].frame <= s_script_frame) {
			hold(s_script[s_script_at].keys);
			s_script_at++;
		}
		if (s_script_at == s_script.size()) {
			s_script_on = false;
		}
		s_script_frame++;
	}
	return true;
}

/*
 * OURS. INPUT hold=KEYS | script=FILE | stop. A script line is
 * "FRAME KEYS", FRAME counted from the script's start, KEYS as for
 * hold= ("-" for none); # starts a comment. A script drives STEP and
 * RUN_TO only - frames run by CONTINUE do not advance it.
 */
static void cmd_input(const char* line, AgentReply& r)
{
	std::string v;
	u32         keys;

	if (agent_arg(line, "hold", &v)) {
		if (!parse_keys(v, &keys)) {
			r.err("bad hold=%s - keys are up down left right a b opt1 opt2 pause, comma separated", v.c_str());
			return;
		}
		hold(keys);
	} else if (agent_arg(line, "script", &v)) {
		FILE* f = fopen(v.c_str(), "r");
		char  text[256];
		int   n = 0;
		if (!f) {
			r.err("cannot read %s", v.c_str());
			return;
		}
		s_script.clear();
		while (fgets(text, sizeof text, f)) {
			n++;
			char* hash = strchr(text, '#');
			if (hash) {
				*hash = 0;
			}
			char  word[128];
			long  fr;
			if (sscanf(text, "%ld %127s", &fr, word) != 2) {
				continue;
			}
			ScriptStep st;
			st.frame = fr;
			if (!parse_keys(word, &st.keys)) {
				fclose(f);
				s_script.clear();
				r.err("%s:%d bad keys %s", v.c_str(), n, word);
				return;
			}
			s_script.push_back(st);
		}
		fclose(f);
		s_script_at = 0;
		s_script_frame = 0;
		s_script_on = !s_script.empty();
	} else if (agent_flag(line, "stop")) {
		s_script_on = false;
		hold(0);
	}
	r.ok("INPUT held=%s script=%s step=%u/%u", key_names(s_held).c_str(),
		 s_script_on ? "on" : "off", (unsigned)s_script_at, (unsigned)s_script.size());
}

/* ---- running ------------------------------------------------------ */

static void ran(AgentReply& r, const char* verb, int done, bool hit)
{
	u16 at = 0;

	r.ok("%s frames=%d frame=%llu pc=$%04x stop=%s", verb, done, frame(), pc(),
		 hit ? "break" : agent_cancelled() ? "cancel" : "done");
	if (hit && s_core->GetM6502()->GetBreakpointHitAddress(&at)) {
		r.head += " ";
		char buf[32];
		sprintf(buf, "at=$%04x", at);
		r.head += buf;
	}
}

/*
 * OURS. n ticks: each runs to the next arrival at the tick pc with
 * Gearlynx's run-to breakpoint, which stops BEFORE the instruction - the
 * moment the port's g_ram matches, between two goz_host_frame calls.
 * The first from a point inside a tick only finishes that tick. until > 0
 * runs to the arrival at which the count is until instead.
 */
static void run_ticks(const char* verb, long n, long max, AgentReply& r, unsigned long long until = 0)
{
	long done = 0;
	int  frames = 0;
	bool hit = false;

	if (until) {
		n = 1000000;
	}
	while ((until ? g_goz_agent_ticks < until : done < n) && !agent_cancelled()) {
		bool reached;

		frames += agent_run_tick(max, &reached);
		hit = s_last_hit;
		if (!reached) {
			break;
		}
		done++;
	}
	r.ok("%s ticks=%ld tick=%llu frames=%d frame=%llu pc=$%04x stop=%s", verb, done,
		(unsigned long long)g_goz_agent_ticks, frames, frame(), pc(),
		(until ? g_goz_agent_ticks >= until : done == n) ? "done" : agent_cancelled() ? "cancel"
		: hit ? "break" : "no-tick");
}

bool agent_keys_parse(const std::string& text, u32* keys)
{
	return parse_keys(text, keys);
}

void agent_keys_hold(u32 keys, u8* fcb0, u8* fcb1)
{
	hold(keys);
	*fcb0 = *fcb1 = 0;
	for (int k = 0; k < KEY_COUNT; k++) {
		if (keys & (1u << k)) {
			*fcb0 |= k_keys[k].fcb0;
			*fcb1 |= k_keys[k].fcb1;
		}
	}
}

/* OURS. One tick of STEP ticks=1: run to the next arrival at a tick pc. */
int agent_run_tick(long max, bool* reached)
{
	bool hit = false;
	int  frames;

	if (g_goz_agent_tick_npc == 1) {
		s_core->GetM6502()->AddRunToBreakpoint(g_goz_agent_tick_pcs[0]);
	}
	g_goz_agent_tick_run = 1;
	frames = emu_debug_run_frames((int)max, before_frame, &hit);
	g_goz_agent_tick_run = 0;
	s_last_hit = hit;
	*reached = hit && agent_is_tick_pc(pc());
	return frames;
}

static void cmd_step(const char* line, AgentReply& r)
{
	long n = 1;
	long max = 60;
	bool hit;

	if (!need_rom(r) || !need_idle(r)) {
		return;
	}
	if (agent_arg_num(line, "ticks", &n)) {
		agent_arg_num(line, "max", &max);
		if (n < 1 || n > 100000 || max < 1) {
			r.err("STEP ticks=1..100000 [max=frames per tick, default 60]");
			return;
		}
		run_ticks("STEP", n, max, r);
		return;
	}
	agent_arg_num(line, "n", &n);
	if (n < 1 || n > 1000000) {
		r.err("STEP n=1..1000000 frames");
		return;
	}
	int done = emu_debug_run_frames((int)n, before_frame, &hit);
	ran(r, "STEP", done, hit);
}

static void cmd_run_to(const char* line, AgentReply& r)
{
	long   want, max = 600;
	u32    addr;
	bool   hit;

	if (!need_rom(r) || !need_idle(r)) {
		return;
	}
	agent_arg_num(line, "max", &max);
	if (agent_arg_num(line, "tick", &want)) {
		if ((unsigned long long)want <= g_goz_agent_ticks) {
			r.err("already at tick %llu, past %ld", (unsigned long long)g_goz_agent_ticks, want);
			return;
		}
		long tmax = 60;
		agent_arg_num(line, "max", &tmax);
		run_ticks("RUN_TO", 0, tmax, r, (unsigned long long)want);
		return;
	}
	if (agent_arg_num(line, "frame", &want)) {
		if ((unsigned long long)want <= frame()) {
			r.err("already at frame %llu, past %ld - RESET or STATE load to go back", frame(), want);
			return;
		}
		int done = emu_debug_run_frames((int)(want - (long)frame()), before_frame, &hit);
		ran(r, "RUN_TO", done, hit);
		return;
	}
	if (agent_arg_hex(line, "pc", &addr) && addr <= 0xFFFF) {
		s_core->GetM6502()->AddRunToBreakpoint((u16)addr);
		int done = emu_debug_run_frames((int)max, before_frame, &hit);
		ran(r, "RUN_TO", done, hit);
		if (!hit) {
			r.head += " reached=0";
		}
		return;
	}
	r.err("RUN_TO frame=N | pc=HEX [max=frames, default 600]");
}

static void cmd_stepi(const char* line, AgentReply& r)
{
	long n = 1;

	if (!need_rom(r) || !need_idle(r)) {
		return;
	}
	agent_arg_num(line, "n", &n);
	if (n < 1 || n > STEPI_MAX) {
		r.err("STEPI n=1..%d instructions", STEPI_MAX);
		return;
	}
	s_later = LATER_STEPI;
	s_later_left = (int)n;
}

/* ---- memory ------------------------------------------------------- */

static void cmd_read(const char* line, AgentReply& r)
{
	u32  addr;
	long len = 1;
	bool raw = agent_flag(line, "ram");

	if (!agent_arg_hex(line, "addr", &addr) || addr > 0xFFFF) {
		r.err("READ addr=HEX [len=N] [ram]");
		return;
	}
	agent_arg_num(line, "len", &len);
	if (len < 1 || addr + len > 0x10000) {
		r.err("READ len=1..%lu from $%04x", 0x10000 - addr, addr);
		return;
	}
	Memory*     mem = s_core->GetMemory();
	u8*         ram = mem->GetRAM();
	std::string hex;
	char        b[3];
	hex.reserve(len * 2);
	for (long i = 0; i < len; i++) {
		u16 a = (u16)(addr + i);
		sprintf(b, "%02x", raw ? ram[a] : mem->Read<true>(a));
		hex += b;
	}
	r.line("%s", hex.c_str());
	r.ok("READ addr=$%04x len=%ld%s", addr, len, raw ? " ram" : "");
}

static void cmd_write(const char* line, AgentReply& r)
{
	u32         addr, byte;
	std::string hex;
	bool        raw = agent_flag(line, "ram");

	if (!agent_arg_hex(line, "addr", &addr) || addr > 0xFFFF || !agent_arg(line, "hex", &hex)
	 || hex.empty() || hex.size() % 2 || addr + hex.size() / 2 > 0x10000) {
		r.err("WRITE addr=HEX hex=BYTES [ram]");
		return;
	}
	Memory* mem = s_core->GetMemory();
	u8*     ram = mem->GetRAM();
	for (size_t i = 0; i < hex.size(); i += 2) {
		if (!agent_parse_hex(hex.substr(i, 2).c_str(), &byte)) {
			r.err("hex= is not hex at %u", (unsigned)i);
			return;
		}
		u16 a = (u16)(addr + i / 2);
		if (raw) {
			ram[a] = (u8)byte;
		} else {
			mem->Write<true>(a, (u8)byte);
		}
	}
	r.ok("WRITE addr=$%04x len=%u%s", addr, (unsigned)(hex.size() / 2), raw ? " ram" : "");
}

static void cmd_disasm(const char* line, AgentReply& r)
{
	u32  addr;
	long n = 16;

	if (!need_rom(r)) {
		return;
	}
	if (!agent_arg_hex(line, "addr", &addr)) {
		addr = pc();
	}
	agent_arg_num(line, "n", &n);
	if (addr > 0xFFFF || n < 1 || n > 4096) {
		r.err("DISASM [addr=HEX, default pc] [n=1..4096]");
		return;
	}
	u32 end = addr + (u32)n * 3;
	if (end > 0xFFFF) {
		end = 0xFFFF;
	}
	s_core->GetM6502()->DisassembleRange((u16)addr, (u16)end);
	std::vector<DisasmLine> lines = s_adapter->GetDisassembly((u16)addr, (u16)end, true);
	int shown = 0;
	for (size_t i = 0; i < lines.size() && shown < n; i++) {
		if (lines[i].address < addr) {
			continue;
		}
		r.line("$%04x  %-9s %s", lines[i].address, lines[i].bytes.c_str(), lines[i].name.c_str());
		shown++;
	}
	r.ok("DISASM addr=$%04x n=%d", addr, shown);
}

static void cmd_regs(AgentReply& r)
{
	M6502::M6502_State* s = s_core->GetM6502()->GetState();

	r.ok("REGS pc=$%04x a=$%02x x=$%02x y=$%02x s=$%02x p=$%02x frame=%llu", s->PC.GetValue(),
		 s->A.GetValue(), s->X.GetValue(), s->Y.GetValue(), s->S.GetValue(), s->P.GetValue(), frame());
}

static void cmd_setreg(const char* line, AgentReply& r)
{
	std::string name;
	u32         v;

	if (!need_idle(r)) {
		return;
	}
	if (!agent_arg(line, "name", &name) || !agent_arg_hex(line, "value", &v)) {
		r.err("SETREG name=PC|A|X|Y|S|P value=HEX");
		return;
	}
	for (size_t i = 0; i < name.size(); i++) {
		name[i] = (char)toupper((unsigned char)name[i]);
	}
	if (name != "PC" && name != "A" && name != "X" && name != "Y" && name != "S" && name != "P") {
		r.err("SETREG name=PC|A|X|Y|S|P");
		return;
	}
	s_adapter->SetRegister(name, v);
	cmd_regs(r);
}

/* ---- breakpoints -------------------------------------------------- */

static void cmd_break(const char* line, AgentReply& r)
{
	u16 lo, hi;

	if (agent_flag(line, "clear")) {
		s_core->GetM6502()->ResetBreakpoints();
		r.ok("BREAK cleared");
		return;
	}
	if (agent_flag(line, "add") || agent_flag(line, "del")) {
		if (!agent_arg_range(line, "addr", &lo, &hi)) {
			r.err("BREAK add|del addr=HEX|LO-HI [r] [w] [x]");
			return;
		}
		if (agent_flag(line, "del")) {
			s_adapter->ClearBreakpointByAddress(lo, hi == lo ? 0 : hi);
			r.ok("BREAK del addr=$%04x-$%04x", lo, hi);
			return;
		}
		bool rd = agent_flag(line, "r");
		bool wr = agent_flag(line, "w");
		bool ex = agent_flag(line, "x") || (!rd && !wr);
		ensure_debug();
		if (hi == lo) {
			s_adapter->SetBreakpoint(lo, rd, wr, ex);
		} else {
			s_adapter->SetBreakpointRange(lo, hi, rd, wr, ex);
		}
		r.ok("BREAK add addr=$%04x-$%04x%s%s%s", lo, hi, rd ? " r" : "", wr ? " w" : "", ex ? " x" : "");
		return;
	}
	std::vector<BreakpointInfo> bps = s_adapter->ListBreakpoints();
	for (size_t i = 0; i < bps.size(); i++) {
		r.line("addr=$%04x-$%04x%s%s%s%s", bps[i].address1, bps[i].range ? bps[i].address2 : bps[i].address1,
			   bps[i].read ? " r" : "", bps[i].write ? " w" : "", bps[i].execute ? " x" : "",
			   bps[i].enabled ? "" : " disabled");
	}
	r.ok("BREAK count=%u", (unsigned)bps.size());
}

/* ---- files -------------------------------------------------------- */

static bool write_file(const std::string& path, const void* data, size_t size)
{
	FILE* f = fopen(path.c_str(), "wb");
	bool  ok;

	if (!f) {
		return false;
	}
	ok = fwrite(data, 1, size, f) == size;
	return fclose(f) == 0 && ok;
}

static void after_load(void)
{
	srand(AGENT_SEED);
	emu_frame_counter = 0;
	g_goz_agent_ticks = 0;
	goz_debug_notify_state_load();
	hold(s_held);
}

static void cmd_state(const char* line, AgentReply& r)
{
	std::string path;
	json        res;

	if (!need_rom(r) || !agent_arg(line, "path", &path)) {
		r.err("STATE save|load path=FILE");
		return;
	}
	if (agent_flag(line, "save")) {
		res = s_adapter->SaveStateFile(path);
	} else if (agent_flag(line, "load")) {
		if (!need_idle(r)) {
			return;
		}
		res = s_adapter->LoadStateFile(path);
		if (!res.contains("error")) {
			after_load();
		}
	} else {
		r.err("STATE save|load path=FILE");
		return;
	}
	if (res.contains("error")) {
		r.err("%s %s", res["error"].get<std::string>().c_str(), path.c_str());
		return;
	}
	r.ok("STATE %s frame=%llu pc=$%04x", agent_flag(line, "save") ? "saved" : "loaded", frame(), pc());
}

/*
 * OURS. SCREEN path=PNG [vram=FILE]. The PNG is what Gearlynx shows. vram=
 * is what the game drew: Mikey's 32 palette bytes ($FDA0-$FDBF, green
 * then blue/red) followed by the 8160 bytes of the 4bpp frame at DISPADR,
 * the form the port's own frame is compared in.
 */
static void cmd_screen(const char* line, AgentReply& r)
{
	std::string path, vram;
	bool        any = false;

	if (!need_rom(r)) {
		return;
	}
	if (agent_arg(line, "path", &path)) {
		unsigned char* png = NULL;
		int size = emu_get_screenshot_png(&png);
		bool ok = size > 0 && write_file(path, png, (size_t)size);
		free(png);
		if (!ok) {
			r.err("cannot write %s", path.c_str());
			return;
		}
		any = true;
	}
	if (agent_arg(line, "vram", &vram)) {
		Memory* mem = s_core->GetMemory();
		u16     at = s_core->GetMikey()->GetState()->DISPADR.value;
		u8      buf[32 + SCREEN_BYTES];
		for (int i = 0; i < 32; i++) {
			buf[i] = mem->Read<true>((u16)(0xFDA0 + i));
		}
		for (int i = 0; i < SCREEN_BYTES; i++) {
			buf[32 + i] = mem->GetRAM()[(u16)(at + i)];
		}
		if (!write_file(vram, buf, sizeof buf)) {
			r.err("cannot write %s", vram.c_str());
			return;
		}
		any = true;
	}
	if (!any) {
		r.err("SCREEN path=PNG [vram=FILE]");
		return;
	}
	r.ok("SCREEN frame=%llu dispadr=$%04x", frame(), s_core->GetMikey()->GetState()->DISPADR.value);
}

/* OURS. DUMPRAM path=FILE: the 64 KiB RAM array, the port's goz_load_dump form. */
static void cmd_dumpram(const char* line, AgentReply& r)
{
	std::string path;

	if (!need_rom(r) || !agent_arg(line, "path", &path)) {
		r.err("DUMPRAM path=FILE");
		return;
	}
	if (!write_file(path, s_core->GetMemory()->GetRAM(), 0x10000)) {
		r.err("cannot write %s", path.c_str());
		return;
	}
	r.ok("DUMPRAM frame=%llu bytes=65536", frame());
}

/* OURS. AUDIO: Mikey's four channels ($FD20-$FD3F) and the stereo block. */
static void cmd_audio(AgentReply& r)
{
	Memory* mem = s_core->GetMemory();

	for (int ch = 0; ch < 4; ch++) {
		u8 v[8];
		for (int i = 0; i < 8; i++) {
			v[i] = mem->Read<true>((u16)(0xFD20 + ch * 8 + i));
		}
		r.line("ch%d vol=%02x fb=%02x out=%02x shift=%02x backup=%02x ctl=%02x count=%02x other=%02x",
			   ch, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
	}
	r.line("atten=%02x%02x%02x%02x mpan=%02x mstereo=%02x", mem->Read<true>(0xFD40), mem->Read<true>(0xFD41),
		   mem->Read<true>(0xFD42), mem->Read<true>(0xFD43), mem->Read<true>(0xFD44), mem->Read<true>(0xFD50));
	r.ok("AUDIO frame=%llu", frame());
}

/* ---- dispatch ----------------------------------------------------- */

void agent_cmd_status(std::string& out)
{
	char buf[160];
	const char* state = emu_is_empty() ? "empty" : !config_debug.debug ? "free"
						: emu_is_debug_idle() ? "stopped" : "running";

	sprintf(buf, "tick=%llu frame=%llu pc=$%04x state=%s held=%s", (unsigned long long)g_goz_agent_ticks,
		frame(), pc(), state, key_names(s_held).c_str());
	out = buf;
	agent_probe_status(out);
}

static const char* k_help =
	"PAUSE CONTINUE WAIT STEP RUN_TO STEPI RESET LOAD READ WRITE DISASM REGS SETREG "
	"BREAK WATCH HOOK TRACE CALLS STATE SCREEN DUMPRAM GOLDEN INPUT AUDIO GOZ TICK MUTE PATCH QUIT HELP "
	"STATUS "
	"CANCEL";

static void report_line(void* ctx, const char* text)
{
	((AgentReply*)ctx)->line("%s", text);
}

/* OURS. GOZ [type=HEX] [obj=HEX]: goz_report's game state, or one object's bytes. */
static void cmd_goz(const char* line, AgentReply& r)
{
	const u8* ram = s_core->GetMemory()->GetRAM();
	char      head[256];
	u32       v;
	int       type = -1;

	if (agent_arg_hex(line, "obj", &v) && v <= 0xFFFF) {
		goz_report_obj(ram, (unsigned short)v, head, sizeof head);
		r.line("%s", head);
		r.ok("GOZ obj=$%04x", v);
		return;
	}
	if (agent_arg_hex(line, "type", &v)) {
		type = (int)(v & 0xFF);
	}
	goz_report(ram, type, head, sizeof head, report_line, &r);
	r.ok("GOZ tick=%llu %s", (unsigned long long)g_goz_agent_ticks, head);
}

/* OURS. TICK [pc=HEX[,HEX...]] [zero]: the tick pcs and count. */
static void cmd_tick(const char* line, AgentReply& r)
{
	std::string list, out;
	char        buf[8];

	if (agent_arg(line, "pc", &list)) {
		u16 pcs[GOZ_TICK_PC_MAX];
		int n = 0;
		size_t at = 0;

		while (at <= list.size()) {
			size_t end = list.find(',', at);
			u32 v;

			if (end == std::string::npos) {
				end = list.size();
			}
			if (n == GOZ_TICK_PC_MAX || !agent_parse_hex(list.substr(at, end - at).c_str(), &v)
					|| v > 0xFFFF) {
				r.err("TICK pc= takes 1-%d hex addresses, comma-separated", GOZ_TICK_PC_MAX);
				return;
			}
			pcs[n++] = (u16)v;
			at = end + 1;
		}
		memcpy(g_goz_agent_tick_pcs, pcs, sizeof pcs[0] * n);
		g_goz_agent_tick_npc = n;
	}
	if (agent_flag(line, "zero")) {
		g_goz_agent_ticks = 0;
	}
	for (int i = 0; i < g_goz_agent_tick_npc; i++) {
		sprintf(buf, "%s$%04x", i ? "," : "", g_goz_agent_tick_pcs[i]);
		out += buf;
	}
	r.ok("TICK tick=%llu pc=%s frame=%llu", (unsigned long long)g_goz_agent_ticks, out.c_str(), frame());
}

int agent_cmd_execute(const char* line, AgentReply& r)
{
	std::string verb(line, strcspn(line, " "));
	long        ms;

	s_later = LATER_NONE;
	if (verb == "PAUSE") {
		ensure_debug();
		emu_debug_break();
		s_later = LATER_IDLE;
	} else if (verb == "CONTINUE") {
		if (!need_rom(r)) {
			return AGENT_DONE;
		}
		ensure_debug();
		emu_debug_continue();
		r.ok("CONTINUE frame=%llu", frame());
	} else if (verb == "WAIT") {
		ms = 10000;
		agent_arg_num(line, "ms", &ms);
		ensure_debug();
		s_later = LATER_WAIT;
		s_later_until = GetTickCount64() + (ULONGLONG)ms;
	} else if (verb == "STEP") {
		cmd_step(line, r);
	} else if (verb == "RUN_TO") {
		cmd_run_to(line, r);
	} else if (verb == "STEPI") {
		cmd_stepi(line, r);
	} else if (verb == "RESET") {
		if (!need_rom(r)) {
			return AGENT_DONE;
		}
		ensure_debug();
		srand(AGENT_SEED);
		gui_action_reset();
		emu_debug_command = Debug_Command_None;
		after_load();
		r.ok("RESET frame=0 pc=$%04x", pc());
	} else if (verb == "LOAD") {
		std::string path;
		srand(AGENT_SEED);
		if (!agent_arg(line, "rom", &path) || !emu_load_rom(path.c_str())) {
			r.err("LOAD rom=FILE - cannot load it");
			return AGENT_DONE;
		}
		ensure_debug();
		emu_debug_command = Debug_Command_None;
		after_load();
		r.ok("LOAD frame=0 pc=$%04x", pc());
	} else if (verb == "READ") {
		cmd_read(line, r);
	} else if (verb == "WRITE") {
		cmd_write(line, r);
	} else if (verb == "DISASM") {
		cmd_disasm(line, r);
	} else if (verb == "REGS") {
		cmd_regs(r);
	} else if (verb == "SETREG") {
		cmd_setreg(line, r);
	} else if (verb == "BREAK") {
		cmd_break(line, r);
	} else if (verb == "WATCH" || verb == "HOOK") {
		if (agent_flag(line, "stop")) {
			ensure_debug();
		}
		if (verb == "WATCH") {
			agent_probe_watch(line, r);
		} else {
			agent_probe_hook(line, r);
		}
	} else if (verb == "TRACE") {
		agent_probe_trace(line, r);
	} else if (verb == "CALLS") {
		agent_probe_calls(line, r);
	} else if (verb == "STATE") {
		cmd_state(line, r);
	} else if (verb == "SCREEN") {
		cmd_screen(line, r);
	} else if (verb == "DUMPRAM") {
		cmd_dumpram(line, r);
	} else if (verb == "GOLDEN") {
		if (need_rom(r) && need_idle(r) && agent_golden_start(line, s_core, r)) {
			s_later = LATER_GOLDEN;
		}
	} else if (verb == "INPUT") {
		cmd_input(line, r);
	} else if (verb == "GOZ") {
		cmd_goz(line, r);
	} else if (verb == "TICK") {
		cmd_tick(line, r);
	} else if (verb == "AUDIO") {
		cmd_audio(r);
	} else if (verb == "MUTE") {
		bool on = !agent_flag(line, "off");
		emu_audio_mute(on);
		r.ok("MUTE %s", on ? "on" : "off");
	} else if (verb == "PATCH") {
		agent_probe_patch(line, r);
	} else if (verb == "QUIT") {
		application_trigger_quit();
		r.ok("QUIT");
	} else if (verb == "HELP") {
		r.ok("HELP %s", k_help);
	} else {
		r.err("unknown verb %s - %s", verb.c_str(), k_help);
	}
	if (s_later != LATER_NONE && !r.failed) {
		return agent_cmd_poll(r);
	}
	return AGENT_DONE;
}

/*
 * OURS. A deferred verb, once per emu_update: PAUSE and WAIT until the
 * debugger stops, STEPI one instruction per update until its count is
 * done. emu_update runs the step queued here after this returns.
 */
int agent_cmd_poll(AgentReply& r)
{
	bool idle = emu_is_debug_idle();

	if (s_later == LATER_GOLDEN) {
		return agent_golden_poll(r);
	}
	if (s_later == LATER_STEPI) {
		if (idle && s_later_left > 0) {
			s_later_left--;
			emu_debug_step_into();
			return AGENT_LATER;
		}
		if (!idle) {
			return AGENT_LATER;
		}
		cmd_regs(r);
		r.head.replace(0, 4, "STEPI");
		return AGENT_DONE;
	}
	if (!idle) {
		if (s_later == LATER_WAIT && (GetTickCount64() >= s_later_until || agent_cancelled())) {
			r.ok("WAIT running frame=%llu pc=$%04x", frame(), pc());
			return AGENT_DONE;
		}
		return AGENT_LATER;
	}
	r.ok("%s stopped frame=%llu pc=$%04x", s_later == LATER_WAIT ? "WAIT" : "PAUSE", frame(), pc());
	return AGENT_DONE;
}
