/*
 * goz_debug.cpp -- scratch pad (rewrite freely). Do NOT edit goz_debug.h.
 *
 * Idle: godmode patch only. No active file probe.
 */

#include "goz_debug.h"
#include "m6502.h"
#include "memory.h"

static bool s_godmode = false;

static void wb(Memory* m, u16 a, u8 v) { m->Write<true>(a, v); }

static void patch_game(Memory* m)
{
	if (s_godmode)
		wb(m, 0x2381, 0x18); /* CLC = always miss */
	else
		wb(m, 0x2381, 0x38); /* SEC = retail */
}

bool goz_godmode_get(void) { return s_godmode; }
void goz_godmode_set(bool enabled) { s_godmode = enabled; }
void goz_godmode_toggle(void) { goz_godmode_set(!s_godmode); }

void goz_debug_notify_state_load(void) {}

bool goz_debug_hook(M6502* cpu, Memory* memory, u16 pc)
{
	(void)cpu;
	(void)pc;
	if (!memory)
		return false;
	patch_game(memory);
	return false;
}
