/*
 * goz_debug.cpp -- scratch pad (rewrite freely). Do NOT edit goz_debug.h.
 *
 * Idle: godmode patch only. No active file probe.
 */

#include "goz_debug.h"
#include "m6502.h"
#include "memory.h"

static bool s_godmode = false;
static bool s_restore = false;

static void wb(Memory* m, u16 a, u8 v) { m->Write<true>(a, v); }

/*
 * On: $2381 CLC (always miss) before every instruction. Off: SEC
 * (retail) once, so the agent's PATCH of the same byte is left alone.
 */
static void patch_game(Memory* m)
{
	if (s_godmode) {
		wb(m, 0x2381, 0x18);
	} else if (s_restore) {
		wb(m, 0x2381, 0x38);
		s_restore = false;
	}
}

bool goz_godmode_get(void) { return s_godmode; }
void goz_godmode_set(bool enabled) { s_restore = s_godmode && !enabled; s_godmode = enabled; }
void goz_godmode_toggle(void) { goz_godmode_set(!s_godmode); }

void goz_debug_notify_state_load(void) {}

#if defined(GOZ_DEBUG_HOOK)
bool goz_agent_after_exec(u16 next_pc);
#endif

/* After each instruction: the godmode patch, and true at a tick pc of the
 * agent's list (goz_agent_probe.cpp TICKS) to stop there. */
bool goz_debug_hook(M6502* cpu, Memory* memory, u16 pc)
{
	(void)pc;
	if (!memory)
		return false;
	patch_game(memory);
#if defined(GOZ_DEBUG_HOOK)
	if (goz_agent_after_exec(cpu->GetState()->PC.GetValue()))
		return true;
#else
	(void)cpu;
#endif
	return false;
}
