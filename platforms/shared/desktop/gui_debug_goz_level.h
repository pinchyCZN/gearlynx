/*
 * Gearlynx - Lynx Emulator
 * GOZ level select debug window (dock stage poke).
 */

#ifndef GUI_DEBUG_GOZ_LEVEL_H
#define	GUI_DEBUG_GOZ_LEVEL_H

#ifdef GUI_DEBUG_GOZ_LEVEL_IMPORT
    #define EXTERN
#else
    #define EXTERN extern
#endif

EXTERN void gui_debug_window_goz_level(void);

#undef GUI_DEBUG_GOZ_LEVEL_IMPORT
#undef EXTERN
#endif /* GUI_DEBUG_GOZ_LEVEL_H */
