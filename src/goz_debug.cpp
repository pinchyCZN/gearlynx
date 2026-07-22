/*
 * GOZ (Gates of Zendocon) instrumentation hook for Gearlynx.
 */

#include "goz_debug.h"
#include "m6502.h"
#include "memory.h"

bool goz_debug_hook(M6502* cpu, Memory* memory, u16 pc)
{
    if (!cpu || !memory)
        return false;

    M6502::M6502_State* s = cpu->GetState();

    /* Example watches — expand as you RE:
     *   - pc == 0x15CC  update_objects
     *   - pc == 0x0501  main loop
     *   - LE word at $3D/$3E = current object; dump $27 bytes there
     */
    (void)s;
    (void)pc;

    /* Side-effect-free guest reads (disassembler path):
     * u8 lo = memory->Read<true>(0x003D);
     * u8 hi = memory->Read<true>(0x003E);
     * u16 obj = (u16)lo | ((u16)hi << 8);
     */

    /* Return true to pause the debugger after this instruction. */
    return false;
}
