# module_uart2tcp — мост UART2 ↔ TCP / WebSocket-терминал

> **Опциональный модуль.** Подключается через `src_filter` (define-флаг `MODULE_UART2TCP`
> выводится из `src_filter` автоматически, в `build_flags` его указывать не нужно).
> **Работает только на ESP32** и только в составе сборки, содержащей ядро (см. `../../TRS.md` §2.1).

Прозрачный двунаправленный мост между аппаратным **UART2** (RX/TX, настраиваемые пины) и
одним сетевым клиентом: TCP-сокетом (по умолчанию порт 3333) **или** WebSocket-терминалом в
браузере (встроенный минималистичный терминал `term.min.js`). Сеанс эксклюзивен: первый занявший
владеет мостом, второй отклоняется.
UART0 (USB-преобразователь, `core_terminal`/отладка) не затрагивается.

- **Репозиторий:** https://github.com/Arcanum753/module_uart2tcp
- **Папка:** `src/module_uart2tcp/`
- **Флаг активации:** `MODULE_UART2TCP` (генерируется в `src/modules_defines.h` из `src_filter`)
- **Registry:** `object=module_uart2tcp`, `define=MODULE_UART2TCP`, `namespace=uart2tcp`,
  `web=1`, `loop=1`, `res=1`, `prio=50`
- **Env:** `esp32-uart2tcp` (чистый), `esp32-uart2tcp-isp`, `esp32-uart2tcp-swd`,
  `esp32-uart2tcp-rpico` (наследуют `env:esp32-isp/-swd/-rpico`), `esp32-uart2tcp-macros`
  (мост + `module_macros`, наследует `env:esp32_macro`)
- **Только для платформы:** ESP32 (на ESP8266 нет независимого UART с одновременным RX+TX)
- **Зависит от модулей:** — (в базовом env добавлены `module_udp`, `module_otaclient` по образцу
  шаблона; env с макросами — `module_macros`)
- **Зависит от ядра:** `core_web`, `core_sys`, `core_json`, `core_state`, `core_terminal`,
  `core_wifi` (продление «жизни» AP: `notifyApClientActivity()`), `core_task`/EERTOS
  (`SetTask` для отложенных apply/save)

## Назначение

Мост позволяет удалённо работать с последовательным портом внешнего устройства по локальной
сети: TCP-клиент (`nc`, `putty`, скрипт) или браузерный терминал. Данные передаются как есть
(бинарно); направления независимы и не смешиваются.

## Функциональные требования

- FR-U2T-1: Конфиг `/config_uart2tcp.json`: `enabled`, `baud`, `dataBits`, `parity`, `stopBits`,
  `rxPin`, `txPin`, `tcpEnabled`, `tcpPort`, `clientTimeout`.
- FR-U2T-2: UART2 (`HardwareSerial(2)`) с настраиваемым форматом кадра; слово конфигурации
  собирается из `dataBits`/`parity`/`stopBits` по раскладке констант `SERIAL_*`.
- FR-U2T-3: TCP-сервер на `tcpPort` (по умолчанию 3333) с одним активным клиентом.
- FR-U2T-4: WebSocket `/uart2tcp/ws` для веб-терминала (`term.min.js`), только бинарные кадры.
- FR-U2T-5: Эксклюзивный сеанс: второй клиент отклоняется сообщением (TCP) или close-кодом
  `4000 busy` (WS). Завершение: TCP FIN/RST, WS close-frame, `kick`, idle-таймаут.
- FR-U2T-6: Lifecycle по состоянию сети: мост поднимается при `enabled` и (STA connected или
  AP active), останавливается при потере сети (с паузой 3 с) / `enabled=false` / `u2t stop`.
- FR-U2T-7: Весь доступ к UART и TCP — только из главного цикла; WS-колбэки (задача
  `async_tcp`) трогают только ring-буферы и флаги сеанса под `SysLockGuard`.
- FR-U2T-8: Бюджеты: ring UART→net 4096 Б, net→UART 1024 Б; не более 512 Б на направление за
  вызов `loop()`; без `delay()`/`readString()`/блокирующих `readBytes()`.
- FR-U2T-9: Правило apply/save: `set` (терминал/шина) — только RAM; `apply` — перезапуск
  UART/сервера; сохранение — веб `handleSave`, `u2t save`, bus `uart2tcp.save` (отложенное).
- FR-U2T-10: Read-only ресурсы шины + функция `uart2tcp.save` (без `mode`/`save_mode`).
- FR-U2T-11: Терминальная команда `u2t` (`show/set/apply/save/kick/stop/start/help`).
- FR-U2T-12: WS-upgrade защищён одноразовым токеном (`GET /uart2tcp/wstoken`, TTL 10 с) —
  браузер не отправляет digest-auth в handshake.

## Аппаратные интерфейсы

| Интерфейс | Выводы по умолчанию | Примечание |
|-----------|---------------------|------------|
| UART2 RX | GPIO16 | внешний TX чипа → сюда (вход) |
| UART2 TX | GPIO17 | сюда → внешний RX чипа (выход) |

Подключение: **TX внешнего чипа → GPIO16**, **RX внешнего чипа → GPIO17**, общий GND.
Для 5 В-логики обязателен преобразователь уровней. На ESP32-WROOM GPIO16/17 свободны (PSRAM нет,
в отличие от WROVER). Пины программаторов не конфликтуют: ISP 19/23/18/5, SWD/RPICO 21/19/22.
UART0 (GPIO1/3) не используется и не переназначается.

Валидация пинов (`pinValid`): GPIO 0..39; запрещены 1/3 (UART0) и 6..11 (SPI flash);
для TX дополнительно запрещены 34..39 (только вход); `rxPin != txPin`.

## Веб-интерфейс

| Метод | URL | Назначение |
|---|---|---|
| GET | `/uart2tcp/info` | CVT: конфиг + статус (инициализация формы) |
| GET | `/uart2tcp/status` | CVT: только статус (опрос ~1 с) |
| POST | `/uart2tcp/save` | применить + сохранить настройки (валидация на сервере) |
| POST | `/uart2tcp/kick` | разорвать активный сеанс |
| GET | `/uart2tcp/wstoken` | одноразовый токен для WS-upgrade |
| GET | `/uart2tcp/ver` | версия модуля (без авторизации) |

Все маршруты, кроме `/ver`, под `checkAuth`. Страница `uart2tcp.html` (пункт меню —
`web/_menu.html`): встроенный минималистичный терминал `term.min.js` (текст выровнен влево,
как в консоли), статус, настройки UART/TCP. Кнопка терминала одна — переключатель
**Connect/Disconnect** (подпись меняется по состоянию; нажатие во время авто-переподключения
его отменяет). Ассет терминала: `web/term.min.js` (drop-in замена xterm.js + FitAddon:
`window.Terminal`, `window.FitAddon`; поддержка `\r`, `\b`, базовых ANSI SGR-цветов,
`\x1b[2J`, `\x1b[K`, ввод/вставка, `scrollback`).

Состояние формы: скорость — таблица-сетка стандартных значений (4×4) + пункт Custom
(поле ввода, 1..3750000); формат кадра (dataBits/parity/stopBits) — одной строкой;
пины RX/TX — одной строкой. Все кнопки страницы используют единый класс `button-prog`.

Утилита для проверки TCP без PuTTY: `tools/tcp_test.ps1` (отправка строки с/без CR/LF
и чтение потока). Подробная методика стендов — `HIL_TESTING.md`.

## Конфигурация

`/config_uart2tcp.json` (дефолт поставляется в образе FS):

```json
{"enabled":true,"baud":115200,"dataBits":8,"parity":0,"stopBits":1,
 "rxPin":16,"txPin":17,"tcpEnabled":true,"tcpPort":3333,"clientTimeout":300}
```

- `enabled` — мост включён (иначе UART/сервер не поднимаются).
- `baud` — 1..3750000 (UI предлагает 300…2000000 + 512000 + Custom). Верхняя граница —
  75% от теоретических 5 Мбод ESP32 (APB 80 МГц/16).
- `dataBits` — 5..8; `parity` — 0 none / 1 even / 2 odd; `stopBits` — 1..2.
- `rxPin`/`txPin` — см. валидацию выше.
- `tcpEnabled` — поднимать TCP-сервер (при `false` доступен только веб-терминал).
- `tcpPort` — 1..65535; `clientTimeout` — idle-таймаут сеанса, с (0 = выключен), максимум 86400.

## Ресурсы шины (namespace `uart2tcp`)

| Имя | Тип | RW | Смысл |
|---|---|---|---|
| `uart2tcp.enabled` | BOOL | ro | мост включён в конфиге |
| `uart2tcp.connected` | BOOL | ro | есть активный сеанс |
| `uart2tcp.session` | ENUM | ro | `none` / `tcp` / `ws` |
| `uart2tcp.baud` | I32 | ro | текущая скорость UART |
| `uart2tcp.rx_bytes` | I32 | ro | принято из UART (за сеанс) |
| `uart2tcp.tx_bytes` | I32 | ro | отправлено в UART (за сеанс) |
| `uart2tcp.dropped` | I32 | ro | потеряно при переполнении (с момента старта) |

Функция: `uart2tcp.save` (`->`) — отложенное сохранение `/config_uart2tcp.json`.
`mode`/`save_mode` не регистрируются. Состояния обновляются в `loop()` через
`core_state.signal(...)` (дедупликация — на шине).

## Терминал

Регистрация — `terminalRegister()` из `begin()` после загрузки конфига. Компонент
`module_uart2tcp`, команда `u2t`, `editable = true`, справка — `u2t help`.

| Подкоманда | Назначение |
|---|---|
| `u2t show` | конфиг, состояние моста/сеанса, клиент, счётчики, `Config: saved/modified` |
| `u2t set <field> <value>` | только RAM: `baud`, `rxpin`, `txpin`, `databits`, `parity`, `stopbits`, `port`, `timeout`, `enabled`, `tcpenabled` |
| `u2t apply` | перезапуск UART/сервера с текущим RAM-конфигом |
| `u2t save` | запись `/config_uart2tcp.json` |
| `u2t kick` | разрыв активного сеанса |
| `u2t stop` | временно выключить мост (до `u2t start` или перезагрузки) |
| `u2t start` | снова включить мост |
| `u2t help` | справка |

`set` не пишет на FS и не перезапускает UART; `apply` не сохраняет конфиг.

## Слоистая структура

```
module_uart2tcp_types.h     — лимиты, enum сеанса, strUart2TcpConfig
module_uart2tcp.h           — класс CLASS_MODULE_UART2TCP, debug-макрос, extern
module_uart2tcp.cpp         — шаблонный блок: begin/web_Init/ресурсы/конфиг/версии
module_uart2tcp_engine.h    — U2tWsGate (gate WS-upgrade)
module_uart2tcp_engine.cpp  — ring-буферы, lifecycle, TCP accept, pump, WS-события,
                              токен, publishState, отложенные apply/save, loop()
module_uart2tcp_terminal.cpp — команда u2t
module_uart2tcp.ini         — 5 env + секция [registry]
web/                        — uart2tcp.html, _menu.html, config_uart2tcp.json,
                              term.min.js
tools/tcp_test.ps1          — проверка TCP-сессии без PuTTY (send с/без CR/LF + чтение)
HIL_TESTING.md              — методика стендов (4 ESP32 + цели) и результаты прогона
```

Локальный `common_module` не заводится: хелперы ring-буферов нужны только engine
(`static` в `module_uart2tcp_engine.cpp`), валидация пинов/формата — статические методы класса.

## Веб-терминал

`web/term.min.js` — собственный минималистичный drop-in модуль (~4.3 КБ вместо ~490 КБ
`xterm.js` + FitAddon). Предоставляет `window.Terminal` и `window.FitAddon = { FitAddon }`,
совместимые с `uart2tcp.html`: `open`, `write`/`writeln`, `clear`, `reset`, `focus`,
`dispose`, `onData`, `loadAddon`, `options`, `cols`, `rows`, `FitAddon.activate/fit/dispose`.
Поддерживает бинарный поток `Uint8Array` (через `TextDecoder({stream:true})`), `\n`, `\r`
(перезапись строки с сохранением ANSI-цветов соседних ячеек), `\b`, `\t`, базовые SGR-цвета
(`30..37`, `90..97`, bold/22/39/0), `\x1b[2J`, `\x1b[K`, ввод с клавиатуры/вставку и
автопрокрутку. Сторонних ассетов нет; служебные `.gz`-версии не поставляются
(`GZIP_ENABLED` в ядре выключен).

## Согласованность буферов и сеанса (2026-12-17)

- Доступ к `_rxRing`/`_txRing`, `_rxHead/_rxTail/_txHead/_txTail`, `_rxBytes/_txBytes/_dropped`,
  `_lastActivityMs` и флагам сеанса — только под `SysLockGuard`. Вызовы `_uart.read/write`,
  `_tcp.read`, `send(..., MSG_DONTWAIT)`, `_ws.client()/binary()` выполняются вне лока;
  в WS-ветке `pumpNet()` `_rxTail` сдвигается под локом и только при совпадении
  `_session == U2T_SESSION_WS && _wsClientId == id`.
- Старт сеанса: оба ring-буфера и `_rxBytes/_txBytes` сбрасываются в ноль; FIFO UART
  очищается (TCP — сразу в `tcpAccept()` на Core 1, WS — по флагу `_flushUartReq` в начале
  `loop()`). `tcpAccept()` и `WS_EVT_CONNECT` продлевают AP через
  `core_wifi.notifyApClientActivity()`.
- Закрытие сеанса (`sessionClose()` и `WS_EVT_DISCONNECT`): `_rxBytes/_txBytes = 0`;
  в WS-дисконнекте дополнительно `_lastPublishMs = 0` для немедленной публикации состояния.
- Переполнение: при полном `_rxRing`/`_txRing` излишек вычитывается и учитывается в
  `_dropped`; при отсутствии активного сеанса UART дренируется без записи в ring и без
  увеличения `_rxBytes` (старая телеметрия не копится).
- `handleSave()`/`saveNow()` ставят отложенную EERTOS-задачу только при переходе флага
  `_pendingApply/_pendingSave` `false → true`; idle-таймаут считается через 64-битное
  произведение `(uint64_t)clientTimeout * 1000ULL`.
- Сетевые env: `esp32-uart2tcp-macros` наследует `env:esp32_macro` (в `module_macros.ini`
  окружение называется `esp32_macro`, не `esp32-macros`).

## Ограничения и известные особенности

- Только ESP32; ESP8266 не поддерживается.
- Один активный клиент (TCP или WS). Второй TCP-клиент получает `BUSY: session held by <ip>`,
  второй WS — close-код `4000` с причиной `busy`.
- WS-протокол прозрачный, **только бинарные кадры**; текстовые и фрагментированные кадры
  игнорируются (не смешиваем text/binary). Крупная вставка в терминале дробится на кадры
  по 64 байта.
- In-band escape-последовательностей нет (ломают бинарную прозрачность); завершение сеанса —
  только протокольно (FIN/close-frame/kick/таймаут).
- `u2t stop` держится до `u2t start` или перезагрузки (обычный `apply` его не снимает).
- `clientTimeout` закрывает сеанс при отсутствии данных в обе стороны дольше указанного времени.
- DTR/RTS, RFC2217, несколько клиентов, macro-управление мостом — вне скоупа.
- При выключенной HTTP-auth WS-токен не требуется (доступ и так открыт); при включённой —
  токен обязателен.

## Критерии приёмки

- AC-U2T: все 5 env собираются последовательно; в `/state/catalog` есть `uart2tcp.*`;
  страница `uart2tcp.html` открывается, форма сохраняется без перезагрузки; терминал
  подключается по WS и передаёт байты в обе стороны; TCP-клиент (`nc`) получает эхо при
  loopback GPIO16↔GPIO17; второй клиент отклоняется; `u2t kick`/Disconnect client рвут сеанс;
  baud > 3750000 отклоняется (web `400`, терминал — сообщение).

## Проверено на железе (2026-11-26)

Стенд `esp32-uart2tcp` (ESP32-WROOM, мост в сети, `http://192.168.88.116`) + Raspberry Pi Pico
(`rp2040_dirtos`, UART0 GP0/GP1, 115200 8N1):

- WS-терминал: `uptime: MM:SS` идёт непрерывно; введённые символы появляются на SSD1306 цели
  (эхо UART, page 2) — оба направления работают.
- TCP: поток `uptime` читается PuTTY (`Connection type = Raw`); строки, отправленные в TCP,
  доходят до UART (`TX bytes` растёт ровно на длину отправленного) и видны на дисплее цели.
- Ввод в PuTTY в режиме **Telnet** не отправляется (копится до Enter) — для проверки
  использовать Raw или `tools/tcp_test.ps1`. Строка эха на цели очищается по `\r`/`\n`.

Методика остальных стендов (F103, F411, ATmega328P) и диагностика — `HIL_TESTING.md`.

## Ссылки

- Ядро и конвенции: `../../TRS.md`
- Слоистая структура: `../../LAYERS.md`
- Сборка: `../../BUILD.md`
- Реестр компонентов: `../../INVENTORY.md`

> Если модуль читается вне дерева ядра (standalone), корневые документы доступны в
> репозитории ядра avr-fota.
