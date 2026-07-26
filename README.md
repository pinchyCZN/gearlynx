# Gearlynx

- modified to help reverse engineer gates of zendocon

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

Gearlynx is licensed under the GNU General Public License v3.0 License, see [LICENSE](LICENSE) for more information.