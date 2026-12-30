// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Samuil Germanovich Arkanum (https://t.me/Arcanum7)
#if !defined(_MODULE_UART2TCP_TYPES_h)
#define _MODULE_UART2TCP_TYPES_h

// ============================================================
// module_uart2tcp_types.h — define'ы лимитов и структура конфига
// моста UART2 <-> TCP/WebSocket. Реализация: module_uart2tcp.cpp
// (шаблонный блок) и module_uart2tcp_engine.cpp (движок).
// ============================================================

#include <Arduino.h>
#include <stdint.h>

#define CONFIG_FILE_UART2TCP        "/config_uart2tcp.json"

// Пины UART2 по умолчанию (WROOM: GPIO16/17 свободны, PSRAM нет).
#define U2T_RX_PIN_DEFAULT          16
#define U2T_TX_PIN_DEFAULT          17

// Скорость: максимум 3 750 000 (75% от теоретических 5 Мбод ESP32).
#define U2T_BAUD_MIN                1
#define U2T_BAUD_MAX                3750000
#define U2T_BAUD_DEFAULT            115200

// TCP-сервер: порт по умолчанию и idle-таймаут сеанса (секунды, 0 = выкл).
#define U2T_TCP_PORT_DEFAULT        3333
#define U2T_CLIENT_TIMEOUT_DEFAULT  300
#define U2T_CLIENT_TIMEOUT_MAX      86400

// Кольцевые буферы (выделяются один раз в engineBegin): UART->net и net->UART.
#define U2T_RX_RING_SIZE            4096
#define U2T_TX_RING_SIZE            1024

// Приёмный буфер драйвера UART (до begin): запас на высоких скоростях.
#define U2T_UART_RX_BUF             2048

// Бюджет CPU: не более стольких байт на направление за один loop().
#define U2T_PUMP_CHUNK              512

// WebSocket-терминал.
#define U2T_WS_URL                  "/uart2tcp/ws"
#define U2T_WS_TOKEN_LEN            16      // hex-символов в одноразовом токене
#define U2T_WS_TOKEN_TTL_MS         10000   // срок жизни токена
#define U2T_WS_CLOSE_BUSY           4000    // сеанс занят другим клиентом
#define U2T_WS_CLOSE_KICK           4001    // принудительный разрыв (web/терминал)
#define U2T_WS_CLOSE_TIMEOUT        4002    // idle-таймаут
#define U2T_WS_CLOSE_RECONFIG       4003    // смена конфига / остановка моста

// Пауза перед остановкой при кратковременной потере Wi-Fi (защита от
// flap во время сканирования): мост живёт ещё столько мс без сети.
#define U2T_WIFI_LOST_GRACE_MS      3000

// Тип активного сеанса: мост эксклюзивен — первый занявший владеет им.
enum U2tSession : uint8_t {
    U2T_SESSION_NONE = 0,
    U2T_SESSION_TCP,
    U2T_SESSION_WS
};

// Структура конфига — сохраняется в /config_uart2tcp.json.
typedef struct {
    bool     enabled;        // мост включён
    uint32_t baud;           // скорость UART, 1..3750000
    uint8_t  dataBits;       // 5..8
    uint8_t  parity;         // 0 = none, 1 = even, 2 = odd
    uint8_t  stopBits;       // 1..2
    int8_t   rxPin;          // GPIO приёма (внешний TX -> сюда)
    int8_t   txPin;          // GPIO передачи (сюда -> внешний RX)
    bool     tcpEnabled;     // поднимать TCP-сервер
    uint16_t tcpPort;        // порт TCP-сервера, 1..65535
    uint32_t clientTimeout;  // idle-таймаут сеанса, с (0 = выключен)
} strUart2TcpConfig;

#endif // _MODULE_UART2TCP_TYPES_h
