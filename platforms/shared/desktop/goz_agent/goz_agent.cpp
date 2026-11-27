/*
 * OURS. The agent's pipe, mailbox and argument parsing; see goz_agent.h.
 * The design is spin's src/agent/agent_core.c - one client line in, one
 * reply out, verbs parked for the host thread - without its x86 hooks:
 * here the core calls goz_agent_hook.h itself.
 */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "goz_agent.h"

#define AGENT_LINE_MAX (1024 * 1024)
#define AGENT_WAIT_MS  2000

static CRITICAL_SECTION s_mb_lock;
static CRITICAL_SECTION s_call_lock;
static CRITICAL_SECTION s_status_lock;
static HANDLE           s_mb_done;
static volatile LONG    s_pending;
static volatile LONG    s_cancel;
static int              s_deferred;
static std::string      s_mb_line;
static std::string      s_mb_reply;
static AgentReply       s_mb_r;
static std::string      s_status;
static std::string      s_busy;

/* ---- replies ------------------------------------------------------ */

static void append_v(std::string& s, const char* fmt, va_list ap)
{
	char buf[1024];
	int  n = _vsnprintf(buf, sizeof buf - 1, fmt, ap);

	if (n < 0 || n >= (int)sizeof buf - 1) {
		n = (int)sizeof buf - 1;
	}
	buf[n] = 0;
	s += buf;
}

void AgentReply::ok(const char* fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	head.clear();
	append_v(head, fmt, ap);
	va_end(ap);
}

void AgentReply::err(const char* fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	head.clear();
	append_v(head, fmt, ap);
	va_end(ap);
	failed = true;
}

void AgentReply::line(const char* fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	append_v(body, fmt, ap);
	va_end(ap);
	body += '\n';
	lines++;
}

std::string AgentReply::text() const
{
	char n[32];

	if (failed) {
		return "ERR " + head + "\n";
	}
	sprintf(n, " lines=%d\n", lines);
	return "OK " + head + n + body;
}

/* ---- arguments ---------------------------------------------------- */

/*
 * OURS. The line's words after the verb: key=value, key="a value", or
 * a bare word.
 */
static void tokens(const char* line, std::string* keys, std::string* vals, int* count, int max)
{
	const char* p = line;
	int         n = 0;

	while (*p && *p != ' ') {
		p++;
	}
	while (*p && n < max) {
		while (*p == ' ') {
			p++;
		}
		if (!*p) {
			break;
		}
		const char* k = p;
		while (*p && *p != ' ' && *p != '=') {
			p++;
		}
		keys[n].assign(k, p - k);
		vals[n].clear();
		if (*p == '=') {
			p++;
			if (*p == '"') {
				const char* v = ++p;
				while (*p && *p != '"') {
					p++;
				}
				vals[n].assign(v, p - v);
				if (*p == '"') {
					p++;
				}
			} else {
				const char* v = p;
				while (*p && *p != ' ') {
					p++;
				}
				vals[n].assign(v, p - v);
			}
			keys[n] += '=';
		}
		n++;
	}
	*count = n;
}

bool agent_arg(const char* line, const char* key, std::string* out)
{
	std::string keys[32], vals[32];
	std::string want = std::string(key) + "=";
	int         n;

	tokens(line, keys, vals, &n, 32);
	for (int i = 0; i < n; i++) {
		if (_stricmp(keys[i].c_str(), want.c_str()) == 0) {
			*out = vals[i];
			return true;
		}
	}
	return false;
}

bool agent_flag(const char* line, const char* word)
{
	std::string keys[32], vals[32];
	int         n;

	tokens(line, keys, vals, &n, 32);
	for (int i = 0; i < n; i++) {
		if (_stricmp(keys[i].c_str(), word) == 0) {
			return true;
		}
	}
	return false;
}

bool agent_parse_hex(const char* text, u32* out)
{
	char* end;

	if (*text == '$') {
		text++;
	} else if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
		text += 2;
	}
	if (!isxdigit((unsigned char)*text)) {
		return false;
	}
	*out = (u32)strtoul(text, &end, 16);
	return *end == 0;
}

bool agent_arg_hex(const char* line, const char* key, u32* out)
{
	std::string v;

	return agent_arg(line, key, &v) && agent_parse_hex(v.c_str(), out);
}

bool agent_arg_num(const char* line, const char* key, long* out)
{
	std::string v;
	char*       end;
	u32         h;

	if (!agent_arg(line, key, &v) || v.empty()) {
		return false;
	}
	if (v[0] == '$' || (v.size() > 1 && v[0] == '0' && (v[1] == 'x' || v[1] == 'X'))) {
		if (!agent_parse_hex(v.c_str(), &h)) {
			return false;
		}
		*out = (long)h;
		return true;
	}
	*out = strtol(v.c_str(), &end, 10);
	return *end == 0;
}

bool agent_arg_range(const char* line, const char* key, u16* lo, u16* hi)
{
	std::string v;
	u32         a, b;
	size_t      dash;

	if (!agent_arg(line, key, &v)) {
		return false;
	}
	dash = v.find('-');
	if (dash == std::string::npos) {
		if (!agent_parse_hex(v.c_str(), &a) || a > 0xFFFF) {
			return false;
		}
		*lo = *hi = (u16)a;
		return true;
	}
	if (!agent_parse_hex(v.substr(0, dash).c_str(), &a)
	 || !agent_parse_hex(v.substr(dash + 1).c_str(), &b)
	 || a > 0xFFFF || b > 0xFFFF || b < a) {
		return false;
	}
	*lo = (u16)a;
	*hi = (u16)b;
	return true;
}

bool agent_cancelled(void)
{
	return s_cancel != 0;
}

/* ---- the mailbox -------------------------------------------------- */

void goz_agent_service(void)
{
	std::string status;
	int         rc;

	agent_cmd_status(status);
	EnterCriticalSection(&s_status_lock);
	s_status = status;
	LeaveCriticalSection(&s_status_lock);

	if (!s_pending) {
		return;
	}
	EnterCriticalSection(&s_mb_lock);
	if (s_pending) {
		if (s_deferred) {
			rc = agent_cmd_poll(s_mb_r);
		} else {
			s_mb_r = AgentReply();
			rc = agent_cmd_execute(s_mb_line.c_str(), s_mb_r);
		}
		s_deferred = rc == AGENT_LATER;
		if (!s_deferred) {
			s_mb_reply = s_mb_r.text();
			s_pending = 0;
			SetEvent(s_mb_done);
		}
	}
	LeaveCriticalSection(&s_mb_lock);
}

/*
 * OURS. Parks line for goz_agent_service and waits for its reply. A verb
 * the emulator has taken holds the lock until it finishes, so a long
 * STEP is waited for, not abandoned; so is a deferred one. A verb never
 * taken times out. Clients take turns.
 */
static std::string mailbox_call(const std::string& line)
{
	std::string reply;

	EnterCriticalSection(&s_call_lock);
	s_cancel = 0;
	EnterCriticalSection(&s_mb_lock);
	s_mb_line = line;
	s_deferred = 0;
	ResetEvent(s_mb_done);
	s_pending = 1;
	LeaveCriticalSection(&s_mb_lock);
	EnterCriticalSection(&s_status_lock);
	s_busy = line.substr(0, line.find(' '));
	LeaveCriticalSection(&s_status_lock);
	for (;;) {
		if (WaitForSingleObject(s_mb_done, AGENT_WAIT_MS) == WAIT_OBJECT_0) {
			EnterCriticalSection(&s_mb_lock);
			reply = s_mb_reply;
			LeaveCriticalSection(&s_mb_lock);
			break;
		}
		EnterCriticalSection(&s_mb_lock);
		if (s_pending && !s_deferred) {
			s_pending = 0;
			reply = "ERR the emulator is not running its loop - nothing ran\n";
			LeaveCriticalSection(&s_mb_lock);
			break;
		}
		LeaveCriticalSection(&s_mb_lock);
	}
	EnterCriticalSection(&s_status_lock);
	s_busy.clear();
	LeaveCriticalSection(&s_status_lock);
	LeaveCriticalSection(&s_call_lock);
	return reply;
}

/* OURS. STATUS and CANCEL answer here, at once, even mid-STEP. */
static std::string agent_line(std::string line)
{
	std::string reply;
	size_t      sp;

	while (!line.empty() && (line[line.size() - 1] == '\r' || line[line.size() - 1] == ' ')) {
		line.erase(line.size() - 1);
	}
	sp = line.find(' ');
	for (size_t i = 0; i < line.size() && i < sp; i++) {
		line[i] = (char)toupper((unsigned char)line[i]);
	}
	if (line.empty()) {
		return "ERR empty line\n";
	}
	if (line == "STATUS") {
		EnterCriticalSection(&s_status_lock);
		reply = "OK STATUS " + s_status;
		if (!s_busy.empty()) {
			reply += " busy=" + s_busy;
		}
		LeaveCriticalSection(&s_status_lock);
		return reply + " lines=0\n";
	}
	if (line == "CANCEL") {
		s_cancel = 1;
		return s_pending ? "OK CANCEL running=1 lines=0\n" : "OK CANCEL running=0 lines=0\n";
	}
	return mailbox_call(line);
}

/* ---- the pipe ----------------------------------------------------- */

static bool pipe_write(HANDLE pipe, const std::string& text)
{
	const char* p = text.c_str();
	DWORD       left = (DWORD)text.size();
	DWORD       done;

	while (left > 0) {
		if (!WriteFile(pipe, p, left, &done, NULL) || done == 0) {
			return false;
		}
		p += done;
		left -= done;
	}
	return true;
}

/* OURS. One client on its own thread: lines in until it hangs up. */
static DWORD WINAPI pipe_session(void* param)
{
	HANDLE      pipe = (HANDLE)param;
	char        buf[4096];
	DWORD       got;
	std::string line;

	while (ReadFile(pipe, buf, sizeof buf, &got, NULL) && got > 0) {
		for (DWORD i = 0; i < got; i++) {
			if (buf[i] != '\n') {
				if (line.size() < AGENT_LINE_MAX) {
					line += buf[i];
				}
				continue;
			}
			if (!pipe_write(pipe, agent_line(line))) {
				got = 0;
				break;
			}
			line.clear();
		}
	}
	FlushFileBuffers(pipe);
	DisconnectNamedPipe(pipe);
	CloseHandle(pipe);
	return 0;
}

/*
 * OURS. Accepts clients, each on a thread of its own. The first instance
 * is created with FILE_FLAG_FIRST_PIPE_INSTANCE, so a second Gearlynx
 * finds the name taken and serves nothing rather than half the clients.
 */
static DWORD WINAPI agent_thread(void* param)
{
	DWORD first = FILE_FLAG_FIRST_PIPE_INSTANCE;

	(void)param;
	for (;;) {
		HANDLE pipe = CreateNamedPipeA(GOZ_AGENT_PIPE, PIPE_ACCESS_DUPLEX | first,
									   PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT
									   | PIPE_REJECT_REMOTE_CLIENTS,
									   PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, NULL);
		if (pipe == INVALID_HANDLE_VALUE) {
			Log("[GOZ agent] cannot create %s (error %lu) - another Gearlynx has it?",
				GOZ_AGENT_PIPE, GetLastError());
			return 1;
		}
		first = 0;
		if (!ConnectNamedPipe(pipe, NULL) && GetLastError() != ERROR_PIPE_CONNECTED) {
			CloseHandle(pipe);
			continue;
		}
		HANDLE session = CreateThread(NULL, 0, pipe_session, pipe, 0, NULL);
		if (session == NULL) {
			DisconnectNamedPipe(pipe);
			CloseHandle(pipe);
			continue;
		}
		CloseHandle(session);
	}
}

void goz_agent_start(GearlynxCore* core)
{
	InitializeCriticalSection(&s_mb_lock);
	InitializeCriticalSection(&s_call_lock);
	InitializeCriticalSection(&s_status_lock);
	s_mb_done = CreateEventA(NULL, TRUE, FALSE, NULL);
	agent_cmd_init(core);
	HANDLE thread = CreateThread(NULL, 0, agent_thread, NULL, 0, NULL);
	if (thread == NULL) {
		Log("[GOZ agent] cannot start its thread");
		return;
	}
	CloseHandle(thread);
	Log("[GOZ agent] listening on %s", GOZ_AGENT_PIPE);
}
