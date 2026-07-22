/*

 * GOZ debug scratch pad — Phase 1/2 magnifying glass.

 * Implementation lives in goz_debug.cpp (rewrite freely as focus moves).

 * Enabled when GOZ_DEBUG_HOOK is defined (Debug builds).

 */



#ifndef GOZ_DEBUG_H

#define GOZ_DEBUG_H



#include "common.h"



class M6502;

class Memory;



/* After each guest insn. pc = insn that just ran.

 * Return true to request debugger stop. */

bool goz_debug_hook(M6502* cpu, Memory* memory, u16 pc);



#endif /* GOZ_DEBUG_H */


