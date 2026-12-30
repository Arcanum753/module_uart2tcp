# module_uart2tcp — мост UART2 ↔ TCP / WebSocket-терминал

Опциональный модуль ядра [EspModular-Core](https://github.com/Arcanum753/EspModular-Core) (только ESP32): прозрачный двунаправленный мост между
аппаратным UART2 (настраиваемые RX/TX) и одним сетевым клиентом — TCP-сокетом или
веб-терминалом в браузере. Сеанс эксклюзивен: второй клиент получает `BUSY` (TCP) или
close-код `4000` (WS).

## Окружения

- `esp32-uart2tcp` — чистый мост;
- `esp32-uart2tcp-isp` — мост + AVR ISP;
- `esp32-uart2tcp-swd` — мост + STM32 SWD;
- `esp32-uart2tcp-rpico` — мост + RP2040 SWD;
- `esp32-uart2tcp-macros` — мост + `module_macros` (наследует `env:esp32_macro`).

## Веб-ассеты

Каталог `web/`:

- `uart2tcp.html` — страница модуля (терминал, статус, настройки UART/TCP);
- `_menu.html` — пункт меню;
- `config_uart2tcp.json` — конфиг по умолчанию;
- `term.min.js` — встроенный минималистичный веб-терминал (~4.3 КБ, drop-in вместо
  `xterm.js` + FitAddon; глобальные `window.Terminal` и `window.FitAddon`).

## Конфигурация

`/config_uart2tcp.json`:

```json
{"enabled":true,"baud":115200,"dataBits":8,"parity":0,"stopBits":1,
 "rxPin":16,"txPin":17,"tcpEnabled":true,"tcpPort":3333,"clientTimeout":300}
```

## HTTP API

| Метод | URL | Назначение |
|---|---|---|
| GET | `/uart2tcp/info` | конфиг + статус (CVT) |
| GET | `/uart2tcp/status` | статус (CVT) |
| POST | `/uart2tcp/save` | применить и сохранить настройки |
| POST | `/uart2tcp/kick` | разорвать активный сеанс |
| GET | `/uart2tcp/wstoken` | одноразовый токен WS-upgrade (TTL 10 с) |
| GET | `/uart2tcp/ver` | версия модуля |

## Ресурсы шины (`core_state`)

`uart2tcp.enabled`, `connected`, `session` (`none`/`tcp`/`ws`), `baud`, `rx_bytes`,
`tx_bytes`, `dropped` (read-only) и функция `uart2tcp.save` (отложенное сохранение).

## Терминал

Команда `u2t`: `show`, `set <field> <value>` (только RAM), `apply`, `save`, `kick`,
`stop`, `start`, `help`.

## Структура

- `module_uart2tcp_types.h` — лимиты, enum сеанса, `strUart2TcpConfig`;
- `module_uart2tcp.h` / `.cpp` — класс, веб-обработчики, конфиг, версии, ресурсы шины;
- `module_uart2tcp_engine.h` / `.cpp` — ring-буферы, lifecycle, TCP/WS-сеансы, pump, токен;
- `module_uart2tcp_terminal.cpp` — терминальная команда `u2t`;
- `module_uart2tcp.ini` — env и секция `[registry]`;
- `web/` — страница, меню, конфиг и `term.min.js`;
- `tools/tcp_test.ps1` — проверка TCP-сессии без PuTTY;
- `HIL_TESTING.md`, `AGENTS.md` — методика стендов и внутренняя документация.

Подробности по протоколу, ограничениям и тестированию — в `AGENTS.md` и `HIL_TESTING.md`.
