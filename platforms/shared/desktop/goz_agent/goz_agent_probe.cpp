/*
 * OURS. WATCH, HOOK and TRACE, and the two calls the core makes into the
 * agent (src/goz_agent_hook.h).
 *
 * A WATCH fires on a CPU write into its address range; a HOOK fires
 * before the instruction at an address in its range runs. Either can
 * test a condition (when=), log operands, stop the debugger (stop), and
 * disarms itself after max= hits. A hit is a line in the trace ring,
 * stamped with its sequence number and the agent's frame.
 *
 * Writes by Suzy's sprite engine and by the cart loader do not go
 * through Memory::Write and are not seen by a WATCH.
 *
 * TICKS. The game's logic tick starts at LAB_0515 (INC $08) and runs
 * once every few video frames; the port's unit of work is that tick,
 * not a frame. on_exec counts each execution of the tick pc, so the
 * core's hooks stay armed whenever the agent runs: ticks are counted
 * whether or not a probe is set.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <vector>

#include "goz_agent.h"
#include "gui_goz_ship.h"
#include "goz_agent_hook.h"
#include "../emu.h"

#define PROBE_MAX  32
#define LOG_MAX    8
#define COND_MAX   4
#define TRACE_MAX  8192
#define DEFAULT_HITS 1000

int g_goz_agent_armed = 1;
int g_goz_agent_stop = 0;
u64 g_goz_agent_ticks = 0;
u16 g_goz_agent_tick_pc = 0x0515;

enum { OPD_V, OPD_OLD, OPD_A, OPD_X, OPD_Y, OPD_S, OPD_P, OPD_PC, OPD_MEM, OPD_MEMW };

struct Operand
{
	int  kind;
	u16  addr;
	char text[16];
};

struct Cond
{
	Operand opd;
	char    op[3];
	u32     num;
};

struct Probe
{
	bool    used;
	bool    watch;
	u16     lo, hi;
	bool    has_pc;
	u16     pc_lo, pc_hi;
	int     ncond;
	Cond    cond[COND_MAX];
	int     nlog;
	Operand log[LOG_MAX];
	bool    stop;
	int     max;
	int     hits;
	char    tag[24];
};

static Probe                    s_probe[PROBE_MAX];
static std::vector<std::string> s_trace(TRACE_MAX);
static u32                      s_seq;
static int                      s_trace_count;
static u16                      s_pc;
static M6502*                   s_cpu;
static Memory*                  s_mem;

static int s_live;

/*
 * CALLS: executions per pc while on - a routine's entry pc counts its calls -
 * and, apart, the pcs the AI dispatch JMP ($2D) at $165F lands on, read
 * from $2D at the JMP so an IRQ taken before the target cannot lose one.
 */
#define DISPATCH_PC 0x165F
static u32  s_pc_count[0x10000];
static u32  s_disp_count[0x10000];
static bool s_count_on;

static void rearm(void)
{
	s_live = 0;
	for (int i = 0; i < PROBE_MAX; i++) {
		if (s_probe[i].used && s_probe[i].hits < s_probe[i].max) {
			s_live = 1;
		}
	}
}

static void trace_add(const char* text)
{
	char head[48];

	s_seq++;
	sprintf(head, "#%u f=%llu ", s_seq, (unsigned long long)emu_frame_counter);
	s_trace[s_seq % TRACE_MAX] = std::string(head) + text;
	if (s_trace_count < TRACE_MAX) {
		s_trace_count++;
	}
}

/* ---- operands and conditions ------------------------------------- */

static bool parse_operand(const char* t, Operand* o)
{
	static const char* regs[] = { "v", "old", "a", "x", "y", "s", "p", "pc" };
	u32 a;

	strncpy(o->text, t, sizeof o->text - 1);
	o->text[sizeof o->text - 1] = 0;
	for (int i = 0; i < 8; i++) {
		if (_stricmp(t, regs[i]) == 0) {
			o->kind = OPD_V + i;
			return true;
		}
	}
	if (t[0] != '$') {
		return false;
	}
	std::string s(t + 1);
	o->kind = OPD_MEM;
	if (!s.empty() && (s[s.size() - 1] == 'w' || s[s.size() - 1] == 'W')) {
		o->kind = OPD_MEMW;
		s.erase(s.size() - 1);
	}
	if (!agent_parse_hex(s.c_str(), &a) || a > 0xFFFF) {
		return false;
	}
	o->addr = (u16)a;
	return true;
}

static u32 operand_value(const Operand& o, u8 v, u8 old)
{
	M6502::M6502_State* st = s_cpu ? s_cpu->GetState() : NULL;

	switch (o.kind) {
	case OPD_V:    return v;
	case OPD_OLD:  return old;
	case OPD_A:    return st ? st->A.GetValue() : 0;
	case OPD_X:    return st ? st->X.GetValue() : 0;
	case OPD_Y:    return st ? st->Y.GetValue() : 0;
	case OPD_S:    return st ? st->S.GetValue() : 0;
	case OPD_P:    return st ? st->P.GetValue() : 0;
	case OPD_PC:   return s_pc;
	case OPD_MEM:  return s_mem->Read<true>(o.addr);
	case OPD_MEMW: return s_mem->Read<true>(o.addr) | (s_mem->Read<true>((u16)(o.addr + 1)) << 8);
	}
	return 0;
}

/*
 * OURS. when= is up to four tests joined by &&. A test is OPERAND OP
 * NUMBER, OP one of == != < > <= >= & (any bit), or the word changed
 * (v != old). Numbers are hex, like every address.
 */
static bool parse_when(const std::string& text, Probe* p)
{
	static const char* ops[] = { "==", "!=", "<=", ">=", "<", ">", "&" };
	size_t start = 0;

	p->ncond = 0;
	while (start <= text.size()) {
		size_t end = text.find("&&", start);
		std::string t = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
		if (p->ncond == COND_MAX) {
			return false;
		}
		Cond* c = &p->cond[p->ncond];
		if (_stricmp(t.c_str(), "changed") == 0) {
			parse_operand("v", &c->opd);
			strcpy(c->op, "c");
			c->num = 0;
		} else {
			size_t at = std::string::npos;
			int    k;
			for (k = 0; k < 7; k++) {
				at = t.find(ops[k]);
				if (at != std::string::npos) {
					break;
				}
			}
			if (at == std::string::npos
			 || !parse_operand(t.substr(0, at).c_str(), &c->opd)
			 || !agent_parse_hex(t.substr(at + strlen(ops[k])).c_str(), &c->num)) {
				return false;
			}
			strcpy(c->op, ops[k]);
		}
		p->ncond++;
		if (end == std::string::npos) {
			break;
		}
		start = end + 2;
	}
	return true;
}

static bool test(const Probe& p, u8 v, u8 old)
{
	for (int i = 0; i < p.ncond; i++) {
		const Cond& c = p.cond[i];
		u32 x = operand_value(c.opd, v, old);
		bool ok;
		if (c.op[0] == 'c')                          ok = v != old;
		else if (strcmp(c.op, "==") == 0)            ok = x == c.num;
		else if (strcmp(c.op, "!=") == 0)            ok = x != c.num;
		else if (strcmp(c.op, "<=") == 0)            ok = x <= c.num;
		else if (strcmp(c.op, ">=") == 0)            ok = x >= c.num;
		else if (strcmp(c.op, "<") == 0)             ok = x < c.num;
		else if (strcmp(c.op, ">") == 0)             ok = x > c.num;
		else                                         ok = (x & c.num) != 0;
		if (!ok) {
			return false;
		}
	}
	return true;
}

static void hit(Probe& p, const char* what, u8 v, u8 old)
{
	std::string text = what;
	char        buf[48];

	for (int i = 0; i < p.nlog; i++) {
		const Operand& o = p.log[i];
		sprintf(buf, o.kind == OPD_MEMW || o.kind == OPD_PC ? " %s=$%04x" : " %s=$%02x",
				o.text, operand_value(o, v, old));
		text += buf;
	}
	if (p.tag[0]) {
		text += " tag=";
		text += p.tag;
	}
	trace_add(text.c_str());
	p.hits++;
	if (p.stop) {
		g_goz_agent_stop = 1;
	}
	if (p.hits >= p.max) {
		rearm();
	}
}

/* ---- the core's hooks --------------------------------------------- */

void goz_agent_on_exec(M6502* cpu, Memory* memory, u16 pc)
{
	char buf[64];

	s_cpu = cpu;
	s_mem = memory;
	if (s_count_on) {
		s_pc_count[pc]++;
		if (pc == DISPATCH_PC) {
			s_disp_count[memory->Read<true>(0x2d) | (memory->Read<true>(0x2e) << 8)]++;
		}
	}
	s_pc = pc;
	goz_ship_on_exec(memory, pc);
	if (pc == g_goz_agent_tick_pc) {
		g_goz_agent_ticks++;
	}
	if (!s_live) {
		return;
	}
	for (int i = 0; i < PROBE_MAX; i++) {
		Probe& p = s_probe[i];
		if (!p.used || p.watch || p.hits >= p.max || pc < p.lo || pc > p.hi) {
			continue;
		}
		if (!test(p, 0, 0)) {
			continue;
		}
		sprintf(buf, "X pc=$%04x", pc);
		hit(p, buf, 0, 0);
	}
}

void goz_agent_on_write(Memory* memory, u16 address, u8 value)
{
	char buf[64];

	s_mem = memory;
	if (!s_live) {
		return;
	}
	for (int i = 0; i < PROBE_MAX; i++) {
		Probe& p = s_probe[i];
		if (!p.used || !p.watch || p.hits >= p.max || address < p.lo || address > p.hi) {
			continue;
		}
		if (p.has_pc && (s_pc < p.pc_lo || s_pc > p.pc_hi)) {
			continue;
		}
		u8 old = memory->Read<true>(address);
		if (!test(p, value, old)) {
			continue;
		}
		sprintf(buf, "W $%04x=$%02x old=$%02x pc=$%04x", address, value, old, s_pc);
		hit(p, buf, value, old);
	}
}

/* ---- verbs -------------------------------------------------------- */

static void list(bool watch, AgentReply& r)
{
	int n = 0;

	for (int i = 0; i < PROBE_MAX; i++) {
		const Probe& p = s_probe[i];
		if (!p.used || p.watch != watch) {
			continue;
		}
		std::string conds;
		for (int k = 0; k < p.ncond; k++) {
			char c[48];
			if (p.cond[k].op[0] == 'c') {
				strcpy(c, "changed");
			} else {
				sprintf(c, "%s%s%x", p.cond[k].opd.text, p.cond[k].op, p.cond[k].num);
			}
			conds += (k ? "&&" : "") + std::string(c);
		}
		r.line("id=%d %s=%04x-%04x hits=%d max=%d%s%s%s%s tag=%s", i,
			   watch ? "addr" : "pc", p.lo, p.hi, p.hits, p.max,
			   p.stop ? " stop" : "", p.hits >= p.max ? " spent" : "",
			   conds.empty() ? "" : " when=", conds.c_str(), p.tag);
		n++;
	}
	r.ok("%s count=%d", watch ? "WATCH" : "HOOK", n);
}

static void probe_verb(const char* line, bool watch, AgentReply& r)
{
	const char* verb = watch ? "WATCH" : "HOOK";
	std::string v;
	long        id;

	if (agent_flag(line, "list") || strchr(line, ' ') == NULL) {
		list(watch, r);
		return;
	}
	if (agent_flag(line, "clear")) {
		for (int i = 0; i < PROBE_MAX; i++) {
			if (s_probe[i].watch == watch) {
				s_probe[i].used = false;
			}
		}
		rearm();
		r.ok("%s cleared", verb);
		return;
	}
	if (agent_flag(line, "del")) {
		if (!agent_arg_num(line, "id", &id) || id < 0 || id >= PROBE_MAX
		 || !s_probe[id].used || s_probe[id].watch != watch) {
			r.err("%s del needs id= of an armed %s - see %s list", verb, verb, verb);
			return;
		}
		s_probe[id].used = false;
		rearm();
		r.ok("%s del id=%ld", verb, id);
		return;
	}
	if (!agent_flag(line, "add")) {
		r.err("%s add|del|list|clear", verb);
		return;
	}
	Probe p;
	memset(&p, 0, sizeof p);
	p.watch = watch;
	p.max = DEFAULT_HITS;
	if (!agent_arg_range(line, watch ? "addr" : "pc", &p.lo, &p.hi)) {
		r.err("%s add needs %s=HEX or %s=LO-HI", verb, watch ? "addr" : "pc", watch ? "addr" : "pc");
		return;
	}
	if (watch && agent_arg(line, "pc", &v)) {
		if (!agent_arg_range(line, "pc", &p.pc_lo, &p.pc_hi)) {
			r.err("WATCH pc= is the writer's pc: HEX or LO-HI");
			return;
		}
		p.has_pc = true;
	}
	if (agent_arg(line, "when", &v) && !parse_when(v, &p)) {
		r.err("bad when=%s - OPERAND OP HEX [&& ...], OP == != < > <= >= &, or changed", v.c_str());
		return;
	}
	if (agent_arg(line, "log", &v)) {
		size_t start = 0;
		while (start < v.size()) {
			size_t comma = v.find(',', start);
			std::string t = v.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
			if (p.nlog == LOG_MAX || !parse_operand(t.c_str(), &p.log[p.nlog])) {
				r.err("bad log= operand %s - a x y s p pc v old $HHHH $HHHHw, at most %d", t.c_str(), LOG_MAX);
				return;
			}
			p.nlog++;
			if (comma == std::string::npos) {
				break;
			}
			start = comma + 1;
		}
	}
	if (agent_arg_num(line, "max", &id) && id > 0) {
		p.max = (int)id;
	}
	if (agent_arg(line, "tag", &v)) {
		strncpy(p.tag, v.c_str(), sizeof p.tag - 1);
	}
	p.stop = agent_flag(line, "stop");
	p.used = true;
	for (int i = 0; i < PROBE_MAX; i++) {
		if (!s_probe[i].used) {
			s_probe[i] = p;
			rearm();
			r.ok("%s add id=%d %s=%04x-%04x max=%d%s", verb, i, watch ? "addr" : "pc",
				 p.lo, p.hi, p.max, p.stop ? " stop" : "");
			return;
		}
	}
	r.err("all %d probe slots are in use - %s clear or del", PROBE_MAX, verb);
}

void agent_probe_watch(const char* line, AgentReply& r)
{
	probe_verb(line, true, r);
}

void agent_probe_hook(const char* line, AgentReply& r)
{
	probe_verb(line, false, r);
}

/* OURS. TRACE [n=N] [since=SEQ] [clear]: the newest hits, oldest first. */
void agent_probe_trace(const char* line, AgentReply& r)
{
	long n = 200;
	long since = 0;

	if (agent_flag(line, "clear")) {
		s_trace_count = 0;
		r.ok("TRACE cleared seq=%u", s_seq);
		return;
	}
	agent_arg_num(line, "n", &n);
	agent_arg_num(line, "since", &since);
	if (n > TRACE_MAX) {
		n = TRACE_MAX;
	}
	if (n > s_trace_count) {
		n = s_trace_count;
	}
	if (since > 0 && (long)s_seq - since < n) {
		n = (long)s_seq - since;
	}
	if (n < 0) {
		n = 0;
	}
	for (long i = n - 1; i >= 0; i--) {
		r.line("%s", s_trace[(s_seq - i) % TRACE_MAX].c_str());
	}
	r.ok("TRACE seq=%u", s_seq);
}

/*
 * CALLS [on|off] [clear] [list [range=LO-HI]] - executions of each pc
 * since the clear, while on; the port's CALLS counts goz.c functions the
 * same way (README-agent 8.3). The count at a routine's entry is its
 * calls, by JSR or JMP, plus any branch back to that first instruction.
 * list also answers disp= n= for each pc the AI dispatch landed on.
 */
void agent_probe_calls(const char* line, AgentReply& r)
{
	u16 lo = 0, hi = 0xFFFF;
	u64 total = 0;
	int pcs = 0;
	bool list = agent_flag(line, "list");
	std::string range;

	if (agent_flag(line, "on")) {
		s_count_on = true;
	} else if (agent_flag(line, "off")) {
		s_count_on = false;
	}
	if (agent_flag(line, "clear")) {
		memset(s_pc_count, 0, sizeof s_pc_count);
		memset(s_disp_count, 0, sizeof s_disp_count);
	}
	if (agent_arg(line, "range", &range) && !agent_arg_range(line, "range", &lo, &hi)) {
		r.err("CALLS list range=LO-HI");
		return;
	}
	for (u32 pc = lo; pc <= hi; pc++) {
		if (s_pc_count[pc]) {
			pcs++;
			total += s_pc_count[pc];
			if (list) {
				r.line("pc=%04x n=%u", pc, s_pc_count[pc]);
			}
		}
		if (list && s_disp_count[pc]) {
			r.line("disp=%04x n=%u", pc, s_disp_count[pc]);
		}
	}
	r.ok("CALLS on=%d tick=%llu pcs=%d execs=%llu", s_count_on ? 1 : 0,
		(unsigned long long)g_goz_agent_ticks, pcs, (unsigned long long)total);
}

void agent_probe_status(std::string& out)
{
	int w = 0, h = 0;
	char buf[64];

	for (int i = 0; i < PROBE_MAX; i++) {
		if (s_probe[i].used && s_probe[i].hits < s_probe[i].max) {
			if (s_probe[i].watch) {
				w++;
			} else {
				h++;
			}
		}
	}
	sprintf(buf, " watches=%d hooks=%d seq=%u", w, h, s_seq);
	out += buf;
}
