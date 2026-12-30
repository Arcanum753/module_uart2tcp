# module_uart2tcp

Опциональный модуль двунаправленного моста UART2 ↔ TCP/WebSocket с веб-терминалом для [EspModular-Core](https://github.com/Arcanum753/EspModular-Core) (только ESP32).
/ Optional bidirectional UART2 ↔ TCP/WebSocket bridge with an embedded web terminal for EspModular-Core (ESP32 only).

## Features

- Transparent binary bridge between hardware UART2 and one network client: TCP socket (default port `3333`) or browser WebSocket terminal (`term.min.js`).
- Exclusive session: the first client owns the bridge, the second is rejected (`BUSY` for TCP, close code `4000` for WS).
- Configurable UART format and pins; default RX=GPIO16, TX=GPIO17 (`rxPin`/`txPin`).
- WebSocket upgrade protected by a one-time token (`/uart2tcp/wstoken`, TTL 10 s).
- Shared UART0 (GPIO1/3, USB/debug) is untouched; pin validation rejects GPIO1/3, SPI flash pins 6..11 and input-only pins for TX.
- Session lifecycle follows Wi-Fi state; `applyConfig()` restarts UART/TCP without reboot; global `busy` is respected.
- Limits: ring buffers 4096 B (UART→net) and 1024 B (net→UART), up to 512 B per direction per `loop()` call.
- Platforms: ESP32 only (ESP8266 has no independent UART2 with simultaneous RX+TX).
- Environments: `esp32-uart2tcp`, `esp32-uart2tcp-isp`, `esp32-uart2tcp-swd`, `esp32-uart2tcp-rpico`, `esp32-uart2tcp-macros`.

## Resources (`core_state`)

Namespace `uart2tcp` (`prio = 50`):

| Resource | Type | Description |
|---|---|---|
| `uart2tcp.enabled` | BOOL, ro | Bridge enabled in config |
| `uart2tcp.connected` | BOOL, ro | Active client session |
| `uart2tcp.session` | ENUM, ro | `none` / `tcp` / `ws` |
| `uart2tcp.baud` | I32, ro | Current UART baud rate |
| `uart2tcp.rx_bytes` | I32, ro | Bytes received from UART (current session) |
| `uart2tcp.tx_bytes` | I32, ro | Bytes sent to UART (current session) |
| `uart2tcp.dropped` | I32, ro | Bytes dropped on overflow (since boot) |

Function: `uart2tcp.save` (`->`) — deferred save of `/config_uart2tcp.json`. `mode`/`save_mode` are not registered.

## Configuration

`/config_uart2tcp.json`:

```json
{"enabled":true,"baud":115200,"dataBits":8,"parity":0,"stopBits":1,
 "rxPin":16,"txPin":17,"tcpEnabled":true,"tcpPort":3333,"clientTimeout":300}
```

| Field | Description |
|---|---|
| `enabled` | Bridge enabled (UART/server not started when false) |
| `baud` | Baud rate, 1..3750000 (UI suggests standard values + Custom) |
| `dataBits` | 5..8 |
| `parity` | `0` none / `1` even / `2` odd |
| `stopBits` | 1..2 |
| `rxPin`, `txPin` | UART2 GPIO pins (default 16/17; must differ and pass pin validation) |
| `tcpEnabled` | Start TCP server (when false only the web terminal is available) |
| `tcpPort` | TCP port 1..65535 (default 3333) |
| `clientTimeout` | Idle session timeout, seconds (`0` = disabled, max 86400) |

Connection: external TX → GPIO16, external RX ← GPIO17, common GND; use a level shifter for 5 V logic.

## Web & Terminal

Web page: `uart2tcp.html` (`web/_menu.html`) with embedded `term.min.js` terminal, status and UART/TCP settings.

HTTP endpoints:

| Method | Endpoint | Purpose |
|---|---|---|
| GET | `/uart2tcp/info` | CVT: config + status (form init) |
| GET | `/uart2tcp/status` | CVT: status only (polled ~1 s) |
| POST | `/uart2tcp/save` | Apply + save settings (server-side validation) |
| POST | `/uart2tcp/kick` | Drop the active session |
| GET | `/uart2tcp/wstoken` | One-time WS-upgrade token (TTL 10 s) |
| GET | `/uart2tcp/ver` | Module version (no auth) |
| WS | `/uart2tcp/ws?token=` | WebSocket terminal session |

All routes except `/ver` are protected by `checkAuth`.

Terminal command `u2t` (`u2t help`):

| Subcommand | Purpose |
|---|---|
| `u2t show` | Config, bridge/session state, client, counters, saved/modified flag |
| `u2t set <field> <value>` | RAM-only: `baud`, `rxpin`, `txpin`, `databits`, `parity`, `stopbits`, `port`, `timeout`, `enabled`, `tcpenabled` |
| `u2t apply` | Restart UART/server with current RAM config |
| `u2t save` | Save `/config_uart2tcp.json` |
| `u2t kick` | Drop active session |
| `u2t stop` | Temporarily disable bridge until `u2t start` or reboot |
| `u2t start` | Re-enable bridge |
| `u2t help` | Help |

`set` does not write to FS or restart UART; `apply` does not save config.

Tooling: `tools/tcp_test.ps1` for TCP checks without PuTTY; see `HIL_TESTING.md` for test stand procedures.

## Installation

1. Clone this repository into `src/module_uart2tcp` (or run `python python/fetch_modules.py --env esp32-uart2tcp`).
2. Add `+<module_uart2tcp/>` to the target env `src_filter`.
3. Add `src/module_uart2tcp/module_uart2tcp.ini` to `extra_configs` in `platformio.ini`.
4. Build the env; the module is registered via `[registry]`.

```bash
pio run -e esp32-uart2tcp
```

See [`AGENTS.md`](AGENTS.md) for protocol, buffer/session rules and limitations.

## License / Лицензия

[MIT License](LICENSE) — распространяется в виде **«как есть» (as-is)** без гарантий и ответственности автора. При использовании в производных проектах приветствуется ссылка на репозиторий и автора: **Фарсиев Ш. А. (псевдоним — Самуил Германович Арканум, [Arcanum753](https://github.com/Arcanum753))**.
