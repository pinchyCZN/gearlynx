# Gearlynx (GOZ RE fork)

This is a personal fork of **[Gearlynx](https://github.com/drhelius/Gearlynx)** by Ignacio Sanchez
(upstream: https://github.com/drhelius/Gearlynx), modified to help reverse-engineer
**Gates of Zendocon**.

Upstream Gearlynx remains the accurate, cross-platform Atari Lynx emulator. The
additions below are debugging and RE aids for GOZ work. Base upstream commit for
this fork's delta: `db285e112b47993dcdeedb66e3229bbe279c00b9`.

## Fork notes (GOZ RE)

### Gates of Zendocon tooling

- **Per-instruction debug hook** (`GOZ_DEBUG_HOOK` in Debug builds): `src/goz_debug.cpp` /
  `goz_debug.h`, with a recoverable template in `goz_debug_template.cpp`. Scratch-pad probes
  after each guest instruction; optional file logging; re-arms on user savestate load.
- **GOZ god mode**: Debug menu / hotkey (`G` by default). Patches guest `$2381` (`SEC`->`CLC`)
  so AABB hits miss (invulnerability while probing).
- **GOZ level select** window: poke dock stage index `$87` + password/CODE HUD so exiting the
  dock loads the chosen stage (includes secret / blank-CODE entries such as TRYX).

### Debugger UX

- Disassembly / memory editors: **keyboard navigation** (arrows, page up/down).
- Breakpoints: **right-click** to add; **R/W/X flag toggles** on breakpoint rows.
- Disassembly view refresh / "show in memory" style navigation improvements.
- **Save RAM as binary** overlays **live Mikey audio registers** into the dump
  (`$FD20..$FD3F` channels, plus atten/pan/stereo range) so GOZ audio state survives
  dump->PC-port compares.

### Emulation / display aids

- **Fast Forward batch frames** (1-10): while FF is on, emulate N frames per present
  ("super" FF). Hotkeys `[` / `]` adjust; menu under FForward Speed.
- **Fast Sprite Rendering**: menu toggle applies **immediately** (not only after reload).
- **Sprite bounding-box SPRCOLL labels**: optional 2-digit hex object-type labels on boxes
  (useful for GOZ type IDs); hotkey `L` by default.

### Repo / build notes

- Windows VS project updated for the new GOZ debug sources.
- Upstream CI workflows and large logic-analyzer test captures were trimmed in this fork
  (local RE focus, not a full upstream packaging tree).

### Command Line Usage

```
gearlynx [options] [game_file] [symbol_file]

Arguments:
  [game_file]              Game file: accepts ROMs (.lyx, .lnx, .o) or ZIP (.zip)
  [symbol_file]            Optional symbol file for debugging

Options:
  -f, --fullscreen         Start in fullscreen mode
  -w, --windowed           Start in windowed mode with menu visible
      --mcp-stdio          Auto-start MCP server with stdio transport
      --mcp-http           Auto-start MCP server with HTTP transport
      --mcp-router         Enable compact MCP tool routing
      --mcp-http-address A HTTP bind address (default: 127.0.0.1)
      --mcp-http-port N    HTTP port for MCP server (default: 7777)
      --debug-monitor      Start debug monitor TCP server (default port: 6502)
      --debug-monitor-port N Debug monitor port (default: 6502)
      --headless           Run without GUI (requires --mcp-stdio, --mcp-http, or --debug-monitor)
  -v, --version            Display version information
  -h, --help               Display this help message
```

## License

Gearlynx is licensed under the GNU General Public License v3.0 License, see [LICENSE](LICENSE)
for more information. This fork keeps the same GPL-3 terms as upstream
[drhelius/Gearlynx](https://github.com/drhelius/Gearlynx).
