/*
 * GOZ ship state window, and starting a stage directly (the level
 * select window's "Start now"). gui_goz_ship.cpp says how.
 */
#ifndef GUI_GOZ_SHIP_H
#define GUI_GOZ_SHIP_H

#include "gearlynx.h"

void gui_goz_ship_window(void);
const char* goz_ship_start_stage(u8 stage);
void goz_ship_on_exec(Memory* memory, u16 pc);

#endif /* GUI_GOZ_SHIP_H */
