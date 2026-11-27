/*
 * OURS. The two calls the 6502 core makes into the GOZ agent
 * (platforms/shared/desktop/goz_agent/). Debug builds only, under
 * GOZ_DEBUG_HOOK. tools/README-agent.txt is the reference.
 *
 * KEEP THIS FILE STABLE. m6502_inline.h and memory_inline.h include it,
 * so a change here recompiles most of the core - the reason goz_debug.h
 * is frozen (CLAUDE.md rule 5) applies here too.
 *
 * g_goz_agent_armed is non-zero while the agent wants the calls: it
 * counts game ticks at the tick pc, so in practice always. Everything is
 * set and read on the emulator thread, so nothing here is volatile.
 */
#ifndef GOZ_AGENT_HOOK_H
#define GOZ_AGENT_HOOK_H

#include "common.h"

class M6502;
class Memory;

extern int g_goz_agent_armed;
extern int g_goz_agent_stop;

/* Before the instruction at pc runs: HOOK hits, and the writer's pc for WATCH. */
void goz_agent_on_exec(M6502* cpu, Memory* memory, u16 pc);

/* Before a CPU write of value to address lands: WATCH hits. */
void goz_agent_on_write(Memory* memory, u16 address, u8 value);

#endif /* GOZ_AGENT_HOOK_H */
