/*
 * OURS. The GOZ agent: a named pipe, \\.\pipe\gearlynx_goz, that drives
 * the Debug build of Gearlynx for the port work. One line of text in,
 * one reply out. tools/README-agent.txt lists the verbs; tools/gearctl.py
 * is the client.
 *
 *   goz_agent.cpp        the pipe, the mailbox, argument parsing
 *   goz_agent_cmd.cpp    the verbs
 *   goz_agent_probe.cpp  WATCH, HOOK, TRACE, CALLS and PATCH, and the core's hooks
 *   goz_agent_golden.cpp GOLDEN, a whole recording's RAM per tick to a file
 *
 * STATUS and CANCEL answer on the pipe thread. Every other verb waits in
 * a mailbox that goz_agent_service runs on the emulator thread, at the
 * top of emu_update, so nothing a verb changes lands inside a frame.
 */
#ifndef GOZ_AGENT_H
#define GOZ_AGENT_H

#include <string>
#include "gearlynx.h"

#define GOZ_AGENT_PIPE "\\\\.\\pipe\\gearlynx_goz"

/* Emulator thread: once from emu_init, then once per emu_update. */
void goz_agent_start(GearlynxCore* core);
void goz_agent_service(void);

/*
 * A reply: a head line and body lines. Sent as "OK head lines=N" or
 * "ERR head", then the N body lines.
 */
struct AgentReply
{
	bool        failed;
	std::string head;
	std::string body;
	int         lines;

	AgentReply() : failed(false), lines(0) {}
	void ok(const char* fmt, ...);
	void err(const char* fmt, ...);
	void line(const char* fmt, ...);
	std::string text() const;
};

/* What a verb returns: done, or not finished - poll again next service. */
enum { AGENT_DONE = 1, AGENT_LATER = 2 };

/* Arguments: key=value (value may be "quoted") and bare words. */
bool agent_arg(const char* line, const char* key, std::string* out);
bool agent_arg_hex(const char* line, const char* key, u32* out);
bool agent_arg_num(const char* line, const char* key, long* out);
bool agent_arg_range(const char* line, const char* key, u16* lo, u16* hi);
bool agent_flag(const char* line, const char* word);
bool agent_parse_hex(const char* text, u32* out);

/* True once a client has sent CANCEL during the running verb. */
bool agent_cancelled(void);

/* goz_agent_cmd.cpp */
void agent_cmd_init(GearlynxCore* core);
int  agent_cmd_execute(const char* line, AgentReply& r);
int  agent_cmd_poll(AgentReply& r);
void agent_cmd_status(std::string& out);

/* goz_agent_probe.cpp. Ticks: executions of a tick pc ($0515 by default). */
#define GOZ_TICK_PC_MAX 4
extern u64 g_goz_agent_ticks;
extern u16 g_goz_agent_tick_pcs[GOZ_TICK_PC_MAX];
extern int g_goz_agent_tick_npc;
extern int g_goz_agent_tick_run;
bool agent_is_tick_pc(u16 pc);
void agent_probe_watch(const char* line, AgentReply& r);
void agent_probe_hook(const char* line, AgentReply& r);
void agent_probe_trace(const char* line, AgentReply& r);
void agent_probe_calls(const char* line, AgentReply& r);
void agent_probe_patch(const char* line, AgentReply& r);
void agent_probe_status(std::string& out);

/* goz_agent_cmd.cpp, for GOLDEN: keys and one tick as STEP runs them */
bool agent_keys_parse(const std::string& text, u32* keys);
void agent_keys_hold(u32 keys, u8* fcb0, u8* fcb1);
int  agent_run_tick(long max, bool* reached);

/* goz_agent_golden.cpp */
extern int g_goz_golden_on;
bool agent_golden_start(const char* line, GearlynxCore* core, AgentReply& r);
int  agent_golden_poll(AgentReply& r);
void agent_golden_on_exec(M6502* cpu, u16 pc);

#endif /* GOZ_AGENT_H */
