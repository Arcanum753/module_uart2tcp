// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Samuil Germanovich Arkanum (https://t.me/Arcanum7)
#include "core_web/FSWebServerLib.h"

#include <WiFi.h>
#include <HardwareSerial.h>
#include <lwip/sockets.h>
#include <esp_system.h>
#include <errno.h>
#include <new>

#include "core_state/core_state.h"
#include "core_sys/core_sys.h"
#include "core_wifi/core_wifi.h"

#include "module_uart2tcp.h"
#include "common/common.h"
#include "core_sys/eertos.h"

// ============================================================
// Кольцевые буферы: чистые хелперы (используются только engine).
// head — индекс записи, tail — индекс чтения; один байт ёмкости
// теряется, чтобы различать полный и пустой буфер.
// ============================================================

static size_t ringUsed(size_t head, size_t tail, size_t cap) {
    return (head + cap - tail) % cap;
}

static size_t ringFree(size_t head, size_t tail, size_t cap) {
    return cap - 1 - ringUsed(head, tail, cap);
}

// Записывает не более n байт (сколько влезет); возвращает записанное.
static size_t ringWrite(uint8_t *ring, size_t cap, size_t &head, size_t tail,
                        const uint8_t *data, size_t n) {
    size_t space = ringFree(head, tail, cap);
    if (n > space) { n = space; }
    for (size_t i = 0; i < n; i++) {
        ring[head] = data[i];
        head = (head + 1) % cap;
    }
    return n;
}

// Копирует до n байт без сдвига tail; возврат — сколько скопировано.
static size_t ringPeek(const uint8_t *ring, size_t cap, size_t head, size_t tail,
                       uint8_t *out, size_t n) {
    size_t used = ringUsed(head, tail, cap);
    if (n > used) { n = used; }
    for (size_t i = 0; i < n; i++) {
        out[i] = ring[tail];
        tail = (tail + 1) % cap;
    }
    return n;
}

// Подтверждает чтение n байт (сдвиг tail).
static void ringCommit(size_t &tail, size_t cap, size_t n) {
    tail = (tail + n) % cap;
}

// ============================================================
// Состояние TCP-соединения без опоры на errno-эвристику
// WiFiClient::connected() (в core 2.0.17 делает recv() длиной 0 и
// полагается на «залипший» errno). MSG_PEEK длиной 1: >0 — данные,
// 0 — FIN от пира, <0 + EWOULDBLOCK/EAGAIN — живо, иначе — ошибка.
// ============================================================

static int tcpPeerState(int fd) {
    if (fd < 0) { return -1; }
    uint8_t b = 0;
    int r = recv(fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
    if (r > 0) { return 1; }
    if (r == 0) { return 0; }
    if (errno == EWOULDBLOCK || errno == EAGAIN) { return 1; }
    return -1;
}

// ============================================================
// WS-gate: перехват upgrade на /uart2tcp/ws до AsyncWebSocket.
// ============================================================

U2tWsGate::U2tWsGate() {}

bool U2tWsGate::canHandle(AsyncWebServerRequest *request) {
    if (request->method() != HTTP_GET) { return false; }
    if (!request->url().equals(U2T_WS_URL)) { return false; }
    if (!request->isExpectedRequestedConnType(RCT_WS)) { return false; }

    SysLockGuard g;
    // HTTP-auth выключена — токен не нужен. Занятость/остановку моста здесь
    // не проверяем: браузер не видит тело 403 (получает 1006), поэтому
    // причину отдаёт WS_EVT_CONNECT протокольным close-кодом.
    if (core_sys.httpAuthEnabled()) {
        AsyncWebParameter *p = request->getParam("token");
        if (p == nullptr || !module_uart2tcp.tokenConsume(p->value().c_str())) {
            // Невалидный/просроченный токен: перехватываем и отдаём 403.
            return true;
        }
    }
    // Валидный запрос: пропускаем в AsyncWebSocket (вернём false).
    return false;
}

void U2tWsGate::handleRequest(AsyncWebServerRequest *request) {
    request->send(403, "text/plain", "invalid or expired token");
}

// ============================================================
// Инициализация движка
// ============================================================

void CLASS_MODULE_UART2TCP::engineBegin() {
    if (_begun) { return; }
    _rxRing = new (std::nothrow) uint8_t[U2T_RX_RING_SIZE];
    _txRing = new (std::nothrow) uint8_t[U2T_TX_RING_SIZE];
    if (_rxRing == nullptr || _txRing == nullptr) {
        DEBUGUART2TCP("ring alloc failed, bridge disabled\r\n");
        delete[] _rxRing; _rxRing = nullptr;
        delete[] _txRing; _txRing = nullptr;
        return;
    }
    _ws.onEvent(wsEventThunk);
    _begun = true;
}

// ============================================================
// Lifecycle по Wi-Fi и применение конфига
// ============================================================

bool CLASS_MODULE_UART2TCP::wifiReadyGet() const {
    if (WiFi.status() == WL_CONNECTED) { return true; }
    return (WiFi.getMode() & WIFI_AP) != 0;
}

void CLASS_MODULE_UART2TCP::lifecycleStep() {
    bool ready = wifiReadyGet();
    bool want  = _config.enabled && !_manualStop;
    uint32_t now = millis();

    if (ready) {
        _wifiLostSinceMs = 0;
        if (want && !_running) { engineApply(); }
    } else {
        // Кратковременная потеря сети (сканирование) не роняет мост сразу.
        if (_wifiLostSinceMs == 0) { _wifiLostSinceMs = (now != 0) ? now : 1; }
        if (_running && (now - _wifiLostSinceMs) >= U2T_WIFI_LOST_GRACE_MS) { engineStop(); }
    }
    if (!want && _running) { engineStop(); }
}

void CLASS_MODULE_UART2TCP::applyConfig() {
    if (!_begun) { return; }
    if (!_config.enabled || _manualStop || !wifiReadyGet()) {
        engineStop();
        return;
    }
    engineApply();
}

void CLASS_MODULE_UART2TCP::engineApply() {
    // Смена baud/пинов/формата закрывает активный сеанс.
    if (_session != U2T_SESSION_NONE) { sessionClose(U2T_WS_CLOSE_RECONFIG, "reconfig"); }

    if (_uartUp) { _uart.end(); _uartUp = false; }
    _uart.setRxBufferSize(U2T_UART_RX_BUF);
    _uart.begin(_config.baud, serialWord(_config.dataBits, _config.parity, _config.stopBits),
                _config.rxPin, _config.txPin);
    _uartUp = true;

    // WiFiServer::begin игнорируется пока слушает — сначала end().
    if (_serverUp) { _server.end(); _serverUp = false; }
    if (_config.tcpEnabled) {
        _server.begin(_config.tcpPort);
        _server.setNoDelay(true);
        _serverUp = (bool)_server;
    }

    _rxHead = 0; _rxTail = 0;
    _txHead = 0; _txTail = 0;
    _running = true;
    publishState();
    DEBUGUART2TCP("bridge up: baud %u, pins %d/%d, tcp port %u (%s)\r\n",
                  (unsigned)_config.baud, _config.rxPin, _config.txPin,
                  (unsigned)_config.tcpPort, _serverUp ? "listening" : "off");
}

void CLASS_MODULE_UART2TCP::engineStop() {
    if (_session != U2T_SESSION_NONE) { sessionClose(U2T_WS_CLOSE_RECONFIG, "stopped"); }
    if (_uartUp) { _uart.end(); _uartUp = false; }
    if (_serverUp) { _server.end(); _serverUp = false; }
    _tcp.stop();
    _rxHead = 0; _rxTail = 0;
    _txHead = 0; _txTail = 0;
    _running = false;
    publishState();
    DEBUGUART2TCP("bridge stopped\r\n");
}

void CLASS_MODULE_UART2TCP::startBridge() {
    _manualStop = false;
    applyConfig();
}

void CLASS_MODULE_UART2TCP::stopBridge() {
    _manualStop = true;
    engineStop();
}

// ============================================================
// Сеанс: приём TCP, разрыв, kick
// ============================================================

void CLASS_MODULE_UART2TCP::tcpAccept() {
    if (!_serverUp) { return; }
    WiFiClient nc = _server.available();
    if (nc.fd() < 0) { return; }

    if (!_running || _session != U2T_SESSION_NONE) {
        // Второй клиент: best-effort сообщение и разрыв (без блокировок).
        char msg[64];
        int n = snprintf(msg, sizeof(msg), "BUSY: session held by %s\r\n",
                         _sessionIp.toString().c_str());
        if (n > 0) { send(nc.fd(), msg, (size_t)n, MSG_DONTWAIT); }
        nc.stop();
        DEBUGUART2TCP("rejected extra TCP client\r\n");
        return;
    }

    _tcp = nc;
    _tcp.setNoDelay(true);

    // Остаток непрочитанных байт из аппаратного FIFO UART отбрасываем,
    // чтобы старые данные не попали в начало нового сеанса.
    while (_uart.available() > 0) { _uart.read(); }

    {
        SysLockGuard g;
        _session = U2T_SESSION_TCP;
        _sessionIp = _tcp.remoteIP();
        _lastActivityMs = millis();
        // Оба буфера и счётчики — с чистого листа.
        _rxHead = 0; _rxTail = 0;
        _txHead = 0; _txTail = 0;
        _rxBytes = 0; _txBytes = 0;
    }
    core_wifi.notifyApClientActivity();
    DEBUGUART2TCP("TCP session from %s\r\n", _sessionIp.toString().c_str());
    publishState();
}

void CLASS_MODULE_UART2TCP::sessionClose(uint16_t wsCode, const char *reason) {
    if (_session == U2T_SESSION_NONE) { return; }
    U2tSession old = _session;
    if (_session == U2T_SESSION_TCP) { _tcp.stop(); }
    if (_session == U2T_SESSION_WS)  { _ws.close(_wsClientId, wsCode, reason); }
    {
        SysLockGuard g;
        _session = U2T_SESSION_NONE;
        _wsClientId = 0;
        _sessionIp = IPAddress();
        // Счётчики отражают трафик активного сеанса — при закрытии обнуляем.
        _rxBytes = 0; _txBytes = 0;
    }
    publishState();
    DEBUGUART2TCP("session %s closed (%s)\r\n",
                  (old == U2T_SESSION_TCP) ? "tcp" : "ws", reason);
}

void CLASS_MODULE_UART2TCP::requestKick() {
    SysLockGuard g;
    _kickReq = true;
}

void CLASS_MODULE_UART2TCP::kickNow() {
    if (_session != U2T_SESSION_NONE) { sessionClose(U2T_WS_CLOSE_KICK, "kick"); }
}

// ============================================================
// Pump: UART <-> ring-буферы <-> активный сеанс.
// Только главный цикл; не более U2T_PUMP_CHUNK байт на направление.
// ============================================================

void CLASS_MODULE_UART2TCP::pumpUart() {
    if (!_uartUp) { return; }

    // UART -> rxRing. Чтение из _uart — только на Core 1, вне лока;
    // ring-буферы и счётчики (общие с async_tcp) — под SysLockGuard.
    int av = _uart.available();
    if (av > 0) {
        bool sessionNone = false;
        size_t space = 0;
        {
            SysLockGuard g;
            sessionNone = (_session == U2T_SESSION_NONE);
            if (!sessionNone) {
                space = ringFree(_rxHead, _rxTail, U2T_RX_RING_SIZE);
            }
        }

        if (sessionNone) {
            // Без активного сеанса данные никому не нужны: дренируем FIFO,
            // не копим старую телеметрию в ring и не считаем её в _rxBytes.
            while (_uart.available() > 0) {
                int n = _uart.available();
                if (n > (int)U2T_PUMP_CHUNK) { n = (int)U2T_PUMP_CHUNK; }
                if (_uart.read(_pumpBuf, (size_t)n) <= 0) { break; }
            }
        } else if (space == 0) {
            // Сеанс есть, но rxRing полон: вычитываем излишек из UART,
            // чтобы не завис аппаратный FIFO, и учитываем потери.
            size_t n = (size_t)av;
            if (n > U2T_PUMP_CHUNK) { n = U2T_PUMP_CHUNK; }
            int got = _uart.read(_pumpBuf, n);
            if (got > 0) {
                SysLockGuard g;
                _dropped += (uint32_t)got;
            }
        } else {
            size_t n = (size_t)av;
            if (n > U2T_PUMP_CHUNK) { n = U2T_PUMP_CHUNK; }
            if (n > space) { n = space; }
            if (n > 0) {
                int got = _uart.read(_pumpBuf, n);
                if (got > 0) {
                    SysLockGuard g;
                    size_t w = ringWrite(_rxRing, U2T_RX_RING_SIZE, _rxHead, _rxTail,
                                         _pumpBuf, (size_t)got);
                    _rxBytes += (uint32_t)w;
                    if (w < (size_t)got) { _dropped += (uint32_t)((size_t)got - w); }
                    if (_session != U2T_SESSION_NONE) { _lastActivityMs = millis(); }
                }
            }
        }
    }

    // txRing -> UART (по availableForWrite — без блокировок).
    size_t used = 0;
    U2tSession snapSession = U2T_SESSION_NONE;
    uint32_t snapWsId = 0;
    {
        SysLockGuard g;
        used = ringUsed(_txHead, _txTail, U2T_TX_RING_SIZE);
        snapSession = _session;
        snapWsId = _wsClientId;
    }
    if (used > 0) {
        int fw = _uart.availableForWrite();
        if (fw > 0) {
            size_t n = used;
            if (n > U2T_PUMP_CHUNK) { n = U2T_PUMP_CHUNK; }
            if (n > (size_t)fw) { n = (size_t)fw; }
            {
                SysLockGuard g;
                // Между снятием used и peek сеанс мог смениться (сброс ring).
                if (_session == snapSession && _wsClientId == snapWsId) {
                    n = ringPeek(_txRing, U2T_TX_RING_SIZE, _txHead, _txTail, _pumpBuf, n);
                } else {
                    n = 0;
                }
            }
            if (n > 0) {
                size_t w = _uart.write(_pumpBuf, n);
                if (w > 0) {
                    SysLockGuard g;
                    // Коммитим, только если сеанс не сменился: новый коннект
                    // мог сбросить ring в нули, пока шла запись в UART.
                    if (_session == snapSession && _wsClientId == snapWsId) {
                        ringCommit(_txTail, U2T_TX_RING_SIZE, w);
                        _txBytes += (uint32_t)w;
                        if (_session != U2T_SESSION_NONE) { _lastActivityMs = millis(); }
                    }
                }
            }
        }
    }
}

void CLASS_MODULE_UART2TCP::pumpNet() {
    bool isTcp = false;
    {
        SysLockGuard g;
        isTcp = (_session == U2T_SESSION_TCP);
    }
    if (isTcp) {
        // TCP -> txRing.
        int av = _tcp.available();
        if (av > 0) {
            size_t space = 0;
            {
                SysLockGuard g;
                space = ringFree(_txHead, _txTail, U2T_TX_RING_SIZE);
            }
            size_t n = (size_t)av;
            if (n > U2T_PUMP_CHUNK) { n = U2T_PUMP_CHUNK; }
            if (n > space) { n = space; }
            if (n > 0) {
                int got = _tcp.read(_pumpBuf, n);
                if (got > 0) {
                    SysLockGuard g;
                    size_t w = ringWrite(_txRing, U2T_TX_RING_SIZE, _txHead, _txTail,
                                         _pumpBuf, (size_t)got);
                    if (w < (size_t)got) { _dropped += (uint32_t)((size_t)got - w); }
                    _lastActivityMs = millis();
                }
            }
            // Не хватило места в txRing: вычитываем излишек из сокета
            // и учитываем отброшенные байты.
            if ((size_t)av > space) {
                size_t extra = (size_t)av - space;
                if (extra > U2T_PUMP_CHUNK) { extra = U2T_PUMP_CHUNK; }
                if (extra > 0) {
                    int got = _tcp.read(_pumpBuf, extra);
                    if (got > 0) {
                        SysLockGuard g;
                        _dropped += (uint32_t)got;
                    }
                }
            }
        }

        // rxRing -> TCP: неблокирующий send. WiFiClient::write при неполной
        // отправке ретраит select до 10 с — в главном цикле это недопустимо.
        size_t n = 0;
        {
            SysLockGuard g;
            n = ringPeek(_rxRing, U2T_RX_RING_SIZE, _rxHead, _rxTail, _pumpBuf, U2T_PUMP_CHUNK);
        }
        if (n > 0) {
            int sent = send(_tcp.fd(), _pumpBuf, n, MSG_DONTWAIT);
            if (sent > 0) {
                SysLockGuard g;
                ringCommit(_rxTail, U2T_RX_RING_SIZE, (size_t)sent);
            } else if (sent < 0 && errno != EWOULDBLOCK && errno != EAGAIN) {
                sessionClose(0, "tcp send error");
                return;
            }
        }

        // Детект FIN/RST (детерминированно, без errno-эвристики connected()).
        // При FIN сначала дочитываем уже принятые в буфер байты.
        int st = tcpPeerState(_tcp.fd());
        if (st == 0) {
            if (_tcp.available() == 0) {
                sessionClose(0, "tcp closed");
                return;
            }
        } else if (st < 0) {
            sessionClose(0, "tcp error");
            return;
        }
    }

    // WS -> rxRing -> клиент: проверка сеанса, id и копирование порции
    // под SysLockGuard; обращение к клиенту и send — вне лока;
    // сдвиг _rxTail — под локом и только если сеанс/клиент не сменились.
    uint32_t wsId = 0;
    size_t wsN = 0;
    {
        SysLockGuard g;
        if (_session == U2T_SESSION_WS) {
            wsId = _wsClientId;
            wsN = ringPeek(_rxRing, U2T_RX_RING_SIZE, _rxHead, _rxTail, _pumpBuf, U2T_PUMP_CHUNK);
        }
    }
    if (wsId != 0) {
        AsyncWebSocketClient *c = _ws.client(wsId);
        if (c == nullptr) {
            bool same = false;
            {
                SysLockGuard g;
                same = (_session == U2T_SESSION_WS && _wsClientId == wsId);
            }
            if (same) { sessionClose(0, "ws gone"); }
            return;
        }
        // Очередь WS ограничена (WS_MAX_QUEUED_MESSAGES): при переполнении
        // не потребляем из ring — попробуем на следующем тике.
        if (wsN > 0 && c->status() == WS_CONNECTED && c->canSend()) {
            c->binary(_pumpBuf, wsN);
            SysLockGuard g;
            if (_session == U2T_SESSION_WS && _wsClientId == wsId) {
                ringCommit(_rxTail, U2T_RX_RING_SIZE, wsN);
            }
        }
    }
}

// ============================================================
// WS-события (задача async_tcp): только ring-буферы и флаги
// сеанса под SysLockGuard; UART/сетевые write здесь запрещены.
// ============================================================

void CLASS_MODULE_UART2TCP::wsEventThunk(AsyncWebSocket *server, AsyncWebSocketClient *client,
                                         AwsEventType type, void *arg, uint8_t *data, size_t len) {
    (void)server;
    module_uart2tcp.wsEvent(client, type, arg, data, len);
}

void CLASS_MODULE_UART2TCP::wsEvent(AsyncWebSocketClient *client, AwsEventType type,
                                    void *arg, uint8_t *data, size_t len) {
    switch (type) {
        case WS_EVT_CONNECT: {
            bool accept = false;
            bool running = false;
            uint32_t id = 0;
            IPAddress ip;
            {
                SysLockGuard g;
                running = _running;
                if (_begun && _running && _session == U2T_SESSION_NONE) {
                    _session = U2T_SESSION_WS;
                    _wsClientId = client->id();
                    _sessionIp = client->remoteIP();
                    _lastActivityMs = millis();
                    // Оба буфера и счётчики — с чистого листа.
                    _rxHead = 0; _rxTail = 0;
                    _txHead = 0; _txTail = 0;
                    _rxBytes = 0; _txBytes = 0;
                    // Очистку FIFO UART выполнит loop() на Core 1.
                    _flushUartReq = true;
                    accept = true;
                    id = _wsClientId;
                    ip = _sessionIp;
                }
            }
            core_wifi.notifyApClientActivity();
            if (accept) {
                // Пинги помогают детектировать «мёртвый» TCP под WS.
                client->keepAlivePeriod(15);
                DEBUGUART2TCP("WS session %u from %s\r\n", (unsigned)id, ip.toString().c_str());
                publishState();
            } else if (running) {
                // Сеанс занят другим клиентом (код 4000 виден странице).
                client->close(U2T_WS_CLOSE_BUSY, "busy");
            } else {
                // Мост не поднят (выключен/нет сети/u2t stop).
                client->close(U2T_WS_CLOSE_RECONFIG, "stopped");
            }
            break;
        }
        case WS_EVT_DISCONNECT: {
            bool was = false;
            uint32_t id = client->id();
            {
                SysLockGuard g;
                if (_session == U2T_SESSION_WS && id == _wsClientId) {
                    _session = U2T_SESSION_NONE;
                    _wsClientId = 0;
                    _sessionIp = IPAddress();
                    // Счётчики — за активный сеанс; публикацию закрытия
                    // форсируем, не дожидаясь 500-мс тика.
                    _rxBytes = 0; _txBytes = 0;
                    _lastPublishMs = 0;
                    was = true;
                }
            }
            if (was) { DEBUGUART2TCP("WS session %u closed\r\n", (unsigned)id); }
            break;
        }
        case WS_EVT_DATA: {
            AwsFrameInfo *info = (AwsFrameInfo *)arg;
            // Только целые бинарные кадры; text и фрагменты игнорируются
            // (протокол прозрачный, in-band escape нет).
            if (!(info->final && info->index == 0 && info->len == len && info->opcode == WS_BINARY)) {
                break;
            }
            SysLockGuard g;
            if (_session == U2T_SESSION_WS && client->id() == _wsClientId) {
                size_t w = ringWrite(_txRing, U2T_TX_RING_SIZE, _txHead, _txTail, data, len);
                if (w < len) { _dropped += (uint32_t)(len - w); }
                if (w > 0) { _lastActivityMs = millis(); }
            }
            break;
        }
        default:
            break;
    }
}

// ============================================================
// Одноразовый токен WS-upgrade
// ============================================================

void CLASS_MODULE_UART2TCP::tokenIssue() {
    SysLockGuard g;
    snprintf(_wsToken, sizeof(_wsToken), "%08x%08x",
             (unsigned int)esp_random(), (unsigned int)esp_random());
    _wsTokenMs = millis();
    _wsTokenValid = true;
}

// Вызывается под SysLockGuard (gate). Токен гасится при успешном проходе.
bool CLASS_MODULE_UART2TCP::tokenConsume(const char *token) {
    if (!_wsTokenValid || token == nullptr) { return false; }
    if ((millis() - _wsTokenMs) > U2T_WS_TOKEN_TTL_MS) {
        _wsTokenValid = false;
        return false;
    }
    if (strcmp(_wsToken, token) != 0) { return false; }
    _wsTokenValid = false;
    return true;
}

// ============================================================
// Публикация состояний на шину (read-only, дедупликация шиной)
// ============================================================

void CLASS_MODULE_UART2TCP::publishState() {
    SysLockGuard g;
    core_state.signal("uart2tcp.enabled",   BusValue::bo(_config.enabled));
    core_state.signal("uart2tcp.connected", BusValue::bo(_session != U2T_SESSION_NONE));
    core_state.signal("uart2tcp.session",   BusValue::en((int32_t)_session));
    core_state.signal("uart2tcp.baud",      BusValue::i32((int32_t)_config.baud));
    core_state.signal("uart2tcp.rx_bytes",  BusValue::i32((int32_t)_rxBytes));
    core_state.signal("uart2tcp.tx_bytes",  BusValue::i32((int32_t)_txBytes));
    core_state.signal("uart2tcp.dropped",   BusValue::i32((int32_t)_dropped));
}

// ============================================================
// EERTOS-задачи и главный цикл
// ============================================================

void CLASS_MODULE_UART2TCP::deferredApplyTask() {
    if (!module_uart2tcp._pendingApply) { return; }
    module_uart2tcp._pendingApply = false;
    module_uart2tcp.applyConfig();
}

void CLASS_MODULE_UART2TCP::deferredSaveTask() {
    if (!module_uart2tcp._pendingSave) { return; }
    module_uart2tcp._pendingSave = false;
    module_uart2tcp.saveConfig();
}

void CLASS_MODULE_UART2TCP::loop() {
    if (!_begun) { return; }

    // Отложенная очистка FIFO UART (WS открыт из async_tcp): саму
    // очистку выполняем здесь, на Core 1, до насосов.
    bool flushUart = false;
    {
        SysLockGuard g;
        if (_flushUartReq) {
            _flushUartReq = false;
            flushUart = true;
        }
    }
    if (flushUart && _uartUp) {
        while (_uart.available() > 0) {
            int n = _uart.available();
            if (n > (int)U2T_PUMP_CHUNK) { n = (int)U2T_PUMP_CHUNK; }
            if (_uart.read(_pumpBuf, (size_t)n) <= 0) { break; }
        }
    }

    lifecycleStep();

    if (_kickReq) {
        _kickReq = false;
        if (_session != U2T_SESSION_NONE) { sessionClose(U2T_WS_CLOSE_KICK, "kick"); }
    }

    if (_running) {
        tcpAccept();
        pumpUart();
        pumpNet();
        // Idle-таймаут сеанса (0 = выключен). 64-битное произведение:
        // clientTimeout до 86400 с не переполняет 32 бита на границе.
        if (_session != U2T_SESSION_NONE && _config.clientTimeout > 0 &&
            (uint64_t)(millis() - _lastActivityMs) >= (uint64_t)_config.clientTimeout * 1000ULL) {
            sessionClose(U2T_WS_CLOSE_TIMEOUT, "idle timeout");
        }
    }

    uint32_t now = millis();
    if ((now - _lastCleanupMs) >= 5000) {
        _lastCleanupMs = now;
        _ws.cleanupClients();
    }
    if ((now - _lastPublishMs) >= 500) {
        _lastPublishMs = now;
        publishState();
    }
}

// ============================================================
// Чистая валидация
// ============================================================

bool CLASS_MODULE_UART2TCP::pinValid(int pin, bool tx) {
    if (pin < 0 || pin > 39) { return false; }
    if (pin == 1 || pin == 3) { return false; }      // UART0 (core_terminal/отладка)
    if (pin >= 6 && pin <= 11) { return false; }     // SPI flash
    if (tx && pin >= 34) { return false; }           // 34..39 — только вход
    return true;
}

uint32_t CLASS_MODULE_UART2TCP::serialWord(uint8_t dataBits, uint8_t parity, uint8_t stopBits) {
    // Раскладка слова конфигурации — как у констант SERIAL_* в
    // HardwareSerial.h: биты 3:2 — data bits (5->0), 1:0 — parity
    // (0 none, 2 even, 3 odd), 5:4 — stop bits (1 -> 01, 2 -> 11).
    uint32_t w = 0x8000000UL;
    w |= (uint32_t)((dataBits - 5) & 0x3) << 2;
    if (parity == 1) { w |= 0x2; }
    if (parity == 2) { w |= 0x3; }
    w |= (stopBits == 1) ? 0x10 : 0x30;
    return w;
}
