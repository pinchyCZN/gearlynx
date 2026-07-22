/*
 * GOZ (Gates of Zendocon) instrumentation hook for Gearlynx.
 * Enabled when GOZ_DEBUG_HOOK is defined (Debug builds).
 */

#ifndef GOZ_DEBUG_H
#define GOZ_DEBUG_H

#include "common.h"

class M6502;
class Memory;

/* Called after each guest instruction when GOZ_DEBUG_HOOK is set.
 * pc = address of the instruction that just finished (m_prev_opcode_address).
 * Return true to request a debugger stop (sets CPU breakpoint hit). */
bool goz_debug_hook(M6502* cpu, Memory* memory, u16 pc);

#endif /* GOZ_DEBUG_H */
