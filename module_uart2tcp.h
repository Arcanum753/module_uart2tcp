// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Samuil Germanovich Arkanum (https://t.me/Arcanum7)
#if !defined(_MODULE_UART2TCP_h)
#define _MODULE_UART2TCP_h

#include "main.h"

#include "mod_context.h"

#if defined(DEBUG_UART2TCP)
#define DEBUGUART2TCP(...) DBG_MOD("[M_UART2TCP] ", __VA_ARGS__)
#endif
#if !defined(DEBUG_UART2TCP)
#define DEBUGUART2TCP(...)
#endif

#include <WiFi.h>
#include <HardwareSerial.h>

#include "module_uart2tcp_types.h"
#include "module_uart2tcp_engine.h"

// ============================================================
// module_uart2tcp — прозрачный мост UART2 <-> TCP-клиент <->
// WebSocket-терминал (term.min.js). Только ESP32. Сеанс эксклюзивен:
// первый занявший (TCP или WS) владеет мостом, второй отклоняется.
// Весь доступ к UART и TCP — из главного цикла; WS-колбэки трогают
// только ring-буферы и флаги сеанса под SysLockGuard.
// ============================================================
class CLASS_MODULE_UART2TCP {
public:
    CLASS_MODULE_UART2TCP();
    void setFs(fs::LittleFSFS* fs);
    void begin();
    void begin(ModContext& ctx);
    void web_Init();
    void register_resources();
    void loop();
    void terminalRegister();

    // ===== Публичное API =====
    // Перезапуск UART/TCP-сервера с текущим RAM-конфигом (главный цикл).
    void applyConfig();
    // Отложенное сохранение конфига (bus-функция uart2tcp.save).
    void saveNow();
    // Немедленное сохранение конфига (терминал u2t save).
    bool saveConfigNow();
    // Запрос разрыва сеанса из любого контекста (исполняется в loop).
    void requestKick();
    // Разрыв активного сеанса (главный цикл; терминал u2t kick).
    void kickNow();
    // Временное включение/выключение моста (до apply/ребута).
    void startBridge();
    void stopBridge();
    // RAM-конфиг изменён и ещё не сохранён на FS.
    void setConfigDirty()           { _cfgDirty = true; }
    bool configDirtyGet() const     { return _cfgDirty; }

    // Статус для веба/терминала.
    bool       isRunning() const    { return _running; }
    bool       isServerUp() const   { return _serverUp; }
    U2tSession sessionGet() const   { return _session; }
    IPAddress  sessionIpGet() const { return _sessionIp; }
    uint32_t   rxBytesGet() const   { return _rxBytes; }
    uint32_t   txBytesGet() const   { return _txBytes; }
    uint32_t   droppedGet() const   { return _dropped; }
    bool       wifiReadyGet() const;

    // Конфиг в RAM: сеттеры (web/терминал) меняют только память,
    // на FS пишет saveConfig/saveNow (правило apply/save).
    strUart2TcpConfig _config;

    // Чистая валидация (используется web/терминалом/engine).
    static bool     pinValid(int pin, bool tx);
    static uint32_t serialWord(uint8_t dataBits, uint8_t parity, uint8_t stopBits);

private:
    // Терминальные команды (реализация — module_uart2tcp_terminal.cpp)
    static void s_terminalCmd();

    // Версионные методы
    String getVersionStr();
    String getGeneratedTime();
    String getCommitDateStr();
    void html_ver_get(AsyncWebServerRequest *request);

    // Веб-обработчики
    void handleInfo(AsyncWebServerRequest *request);
    void handleStatus(AsyncWebServerRequest *request);
    void handleSave(AsyncWebServerRequest *request);
    void handleKick(AsyncWebServerRequest *request);
    void handleWsToken(AsyncWebServerRequest *request);
    void appendStatusCvt(String &values);

    // Конфиг
    void defaultConfig();
    bool loadConfig();
    bool saveConfig();

    // Движок (реализация — module_uart2tcp_engine.cpp)
    void engineBegin();
    void engineApply();
    void engineStop();
    void lifecycleStep();
    void tcpAccept();
    void pumpUart();
    void pumpNet();
    void sessionClose(uint16_t wsCode, const char *reason);
    void publishState();
    void tokenIssue();
    bool tokenConsume(const char *token);
    void wsEvent(AsyncWebSocketClient *client, AwsEventType type, void *arg, uint8_t *data, size_t len);
    static void wsEventThunk(AsyncWebSocket *server, AsyncWebSocketClient *client,
                             AwsEventType type, void *arg, uint8_t *data, size_t len);
    static void deferredApplyTask();
    static void deferredSaveTask();

    friend class U2tWsGate;

protected:
    fs::LittleFSFS* _fs;

    // Аппаратура и сеть (доступ только из главного цикла).
    HardwareSerial _uart;
    WiFiServer     _server;
    WiFiClient     _tcp;
    AsyncWebSocket _ws;
    U2tWsGate      _gate;

    // Кольцевые буферы: UART->net (rx) и net->UART (tx).
    uint8_t* _rxRing;
    uint8_t* _txRing;
    size_t   _rxHead;
    size_t   _rxTail;
    size_t   _txHead;
    size_t   _txTail;
    uint8_t  _pumpBuf[U2T_PUMP_CHUNK];

    // Сеанс и счётчики.
    U2tSession _session;
    IPAddress  _sessionIp;
    uint32_t   _wsClientId;
    uint32_t   _lastActivityMs;
    uint32_t   _rxBytes;      // принято из UART (за сеанс)
    uint32_t   _txBytes;      // отправлено в UART (за сеанс)
    uint32_t   _dropped;      // потеряно при переполнении (с момента старта)

    // Флаги состояния.
    bool _begun;          // движок инициализирован (буферы выделены)
    bool _running;        // мост поднят (UART + сервер)
    bool _manualStop;     // временная остановка (u2t stop)
    bool _uartUp;
    bool _serverUp;
    bool _cfgDirty;       // RAM отличается от FS
    bool _pendingApply;
    bool _pendingSave;
    bool _kickReq;
    bool _flushUartReq;   // запрос очистки FIFO UART (WS открыт из async_tcp)

    // Lifecycle по Wi-Fi и периодические действия.
    uint32_t _wifiLostSinceMs;   // 0 — сеть есть
    uint32_t _lastCleanupMs;
    uint32_t _lastPublishMs;

    // Одноразовый токен для WS-upgrade.
    char     _wsToken[U2T_WS_TOKEN_LEN + 1];
    uint32_t _wsTokenMs;
    bool     _wsTokenValid;
};

extern CLASS_MODULE_UART2TCP module_uart2tcp;

#endif // _MODULE_UART2TCP_h
