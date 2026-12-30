// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Samuil Germanovich Arkanum (https://t.me/Arcanum7)
#include "core_web/FSWebServerLib.h"

#include <WiFi.h>

#include "core_json/core_json.h"
#include "core_state/core_state.h"
#include "core_sys/core_sys.h"
#include "core_wifi/core_wifi.h"
#include "core_terminal/core_terminal.h"

#include "module_uart2tcp.h"
#include "common/common.h"
#include "module_uart2tcp_version.h"
#include "core_sys/eertos.h"

// ============================================================
// ГЛОБАЛЬНЫЕ ОБЪЕКТЫ И ПЕРЕМЕННЫЕ
// ============================================================

CLASS_MODULE_UART2TCP module_uart2tcp;

// Имена ENUM-ресурса uart2tcp.session (статические строки — живут вечно).
static const char* const kSessionNames[] = { "none", "tcp", "ws" };

// Bus-функция сохранения (uart2tcp.save): ставит отложенное сохранение конфига.
static int uart2tcpBusSave(void* user, int argc, const BusValue* argv, BusValue& result) {
    (void)user; (void)argc; (void)argv; (void)result;
    module_uart2tcp.saveNow();
    return BUS_OK;
}

CLASS_MODULE_UART2TCP::CLASS_MODULE_UART2TCP()
    : _uart(2),
      _server(U2T_TCP_PORT_DEFAULT),
      _ws(U2T_WS_URL) {
    _fs = nullptr;
    _rxRing = nullptr;
    _txRing = nullptr;
    _rxHead = 0; _rxTail = 0;
    _txHead = 0; _txTail = 0;
    _session = U2T_SESSION_NONE;
    _wsClientId = 0;
    _lastActivityMs = 0;
    _rxBytes = 0; _txBytes = 0; _dropped = 0;
    _begun = false;
    _running = false;
    _manualStop = false;
    _uartUp = false;
    _serverUp = false;
    _cfgDirty = false;
    _pendingApply = false;
    _pendingSave = false;
    _kickReq = false;
    _flushUartReq = false;
    _wifiLostSinceMs = 0;
    _lastCleanupMs = 0;
    _lastPublishMs = 0;
    _wsToken[0] = 0;
    _wsTokenMs = 0;
    _wsTokenValid = false;
}

// ============================================================
// setFs()
// ============================================================
void CLASS_MODULE_UART2TCP::setFs(fs::LittleFSFS* fs) {
    _fs = fs;
}

// ============================================================
// begin()
// ============================================================
void CLASS_MODULE_UART2TCP::begin() {
    DEBUGUART2TCP("%s\r\n", __FUNCTION__);

    // Загрузка или создание конфига по умолчанию.
    defaultConfig();
    if (loadConfig() == false) { saveConfig(); }

    // Ring-буферы и WS-события; сервер/UART поднимет lifecycle по Wi-Fi.
    engineBegin();

    // Терминальные команды регистрируем после загрузки конфига.
    terminalRegister();

    publishState();
}

void CLASS_MODULE_UART2TCP::begin(ModContext& ctx) {
    _fs = ctx.fs;
    begin();
}

// ============================================================
// web_Init()
// ============================================================
void CLASS_MODULE_UART2TCP::web_Init() {
    DEBUGUART2TCP("%s\r\n", __FUNCTION__);

    // AJAX — конфиг + статус (инициализация формы).
    ESPHTTPServer.on("/uart2tcp/info", HTTP_GET, [this](AsyncWebServerRequest *request) {
        if (!ESPHTTPServer.checkAuth(request)) { return request->requestAuthentication(); }
        this->handleInfo(request);
    });

    // AJAX — только статус (опрос ~1 с без перезаписи формы).
    ESPHTTPServer.on("/uart2tcp/status", HTTP_GET, [this](AsyncWebServerRequest *request) {
        if (!ESPHTTPServer.checkAuth(request)) { return request->requestAuthentication(); }
        this->handleStatus(request);
    });

    // AJAX — применить + сохранить настройки.
    ESPHTTPServer.on("/uart2tcp/save", HTTP_POST, [this](AsyncWebServerRequest *request) {
        if (!ESPHTTPServer.checkAuth(request)) { return request->requestAuthentication(); }
        this->handleSave(request);
    });

    // AJAX — разорвать активный сеанс.
    ESPHTTPServer.on("/uart2tcp/kick", HTTP_POST, [this](AsyncWebServerRequest *request) {
        if (!ESPHTTPServer.checkAuth(request)) { return request->requestAuthentication(); }
        this->handleKick(request);
    });

    // Одноразовый токен для WS-upgrade (браузер не шлёт digest в handshake).
    ESPHTTPServer.on("/uart2tcp/wstoken", HTTP_GET, [this](AsyncWebServerRequest *request) {
        if (!ESPHTTPServer.checkAuth(request)) { return request->requestAuthentication(); }
        this->handleWsToken(request);
    });

    // Версия модуля (без авторизации — по образцу template).
    ESPHTTPServer.on("/uart2tcp/ver", HTTP_GET, [this](AsyncWebServerRequest *request) {
        this->html_ver_get(request);
    });

    // WS: gate-обработчик СТРОГО ДО AsyncWebSocket (порядок addHandler =
    // порядок перебора): невалидный upgrade gate отдаёт 403 сам,
    // валидный пропускает в _ws.
    ESPHTTPServer.addHandler(&_gate);
    ESPHTTPServer.addHandler(&_ws);
}

// ============================================================
// register_resources() — публикация ресурсов на шине core_state
// ============================================================
// Ресурсы read-only: состояния моста и счётчики. Функция save —
// контракт ядра «res=1 ⇒ save». Без mode-ресурса (save_mode не нужен).
// Каталог /macros/resources.json собирается при сборке ФС.
void CLASS_MODULE_UART2TCP::register_resources() {
    DEBUGUART2TCP("%s\r\n", __FUNCTION__);

    core_state.regState("enabled",   BusValue::BOOL, "bridge enabled (config)", false);
    core_state.regState("connected", BusValue::BOOL, "active client session", false);
    core_state.regEnum("session", 3, kSessionNames, "active session transport");
    core_state.regState("baud",      BusValue::I32, "UART baud rate", false);
    core_state.regState("rx_bytes",  BusValue::I32, "UART RX bytes (current session)", false);
    core_state.regState("tx_bytes",  BusValue::I32, "UART TX bytes (current session)", false);
    core_state.regState("dropped",   BusValue::I32, "bytes dropped on overflow (since boot)", false);

    core_state.regFunc("save", "->", "persist /config_uart2tcp.json", uart2tcpBusSave, nullptr);
}

// ============================================================
// Веб-обработчики
// ============================================================
void CLASS_MODULE_UART2TCP::handleInfo(AsyncWebServerRequest *request) {
    DEBUGUART2TCP("%s\r\n", __FUNCTION__);
    String values = "";
    values += "enabled|"       + String(_config.enabled ? "checked" : "")   + "|chk\n";
    values += "baud|"          + String(_config.baud)                       + "|input\n";
    values += "dataBits|"      + String(_config.dataBits)                   + "|select\n";
    values += "parity|"        + String(_config.parity)                     + "|select\n";
    values += "stopBits|"      + String(_config.stopBits)                   + "|select\n";
    values += "rxPin|"         + String(_config.rxPin)                      + "|input\n";
    values += "txPin|"         + String(_config.txPin)                      + "|input\n";
    values += "tcpEnabled|"    + String(_config.tcpEnabled ? "checked" : "") + "|chk\n";
    values += "tcpPort|"       + String(_config.tcpPort)                    + "|input\n";
    values += "clientTimeout|" + String(_config.clientTimeout)              + "|input\n";
    appendStatusCvt(values);
    request->send(200, "text/plain", values);
}

void CLASS_MODULE_UART2TCP::handleStatus(AsyncWebServerRequest *request) {
    String values = "";
    appendStatusCvt(values);
    request->send(200, "text/plain", values);
}

// Общий блок статуса для handleInfo/handleStatus.
void CLASS_MODULE_UART2TCP::appendStatusCvt(String &values) {
    const char* sname = "none";
    if (_session == U2T_SESSION_TCP) { sname = "tcp"; }
    if (_session == U2T_SESSION_WS)  { sname = "ws"; }

    String wifi = "no network";
    if (WiFi.status() == WL_CONNECTED) { wifi = "STA connected"; }
    else if ((WiFi.getMode() & WIFI_AP) != 0) { wifi = "AP active"; }

    values += "u2t_running|" + String(_running ? "running" : "stopped") + "|div\n";
    values += "u2t_server|"  + String(_serverUp ? ("listening :" + String(_config.tcpPort)) : String("off")) + "|div\n";
    values += "u2t_session|" + String(sname) + "|div\n";
    values += "u2t_client|"  + String((_session != U2T_SESSION_NONE) ? _sessionIp.toString() : String("-")) + "|div\n";
    values += "u2t_rx|"      + String(_rxBytes) + "|div\n";
    values += "u2t_tx|"      + String(_txBytes) + "|div\n";
    values += "u2t_dropped|" + String(_dropped) + "|div\n";
    values += "u2t_wifi|"    + wifi + "|div\n";
    values += "u2t_config|"  + String(_cfgDirty ? "modified" : "saved") + "|div\n";
}

void CLASS_MODULE_UART2TCP::handleSave(AsyncWebServerRequest *request) {
    DEBUGUART2TCP("%s\r\n", __FUNCTION__);

    // Разбор в копию: невалидное поле отклоняет весь запрос (400),
    // текущий конфиг не трогается.
    strUart2TcpConfig cfg = _config;
    for (uint8_t i = 0; i < request->args(); i++) {
        String name = request->argName(i);
        String val  = request->arg(i);

        if (name == "enabled")    { cfg.enabled = (val == "true"); continue; }
        if (name == "tcpEnabled") { cfg.tcpEnabled = (val == "true"); continue; }
        if (name == "baud") {
            long v = val.toInt();
            if (v < U2T_BAUD_MIN || v > U2T_BAUD_MAX) {
                request->send(400, "text/plain", "bad baud (1..3750000)");
                return;
            }
            cfg.baud = (uint32_t)v;
            continue;
        }
        if (name == "dataBits") {
            long v = val.toInt();
            if (v < 5 || v > 8) { request->send(400, "text/plain", "bad dataBits (5..8)"); return; }
            cfg.dataBits = (uint8_t)v;
            continue;
        }
        if (name == "parity") {
            long v = val.toInt();
            if (v < 0 || v > 2) { request->send(400, "text/plain", "bad parity (0..2)"); return; }
            cfg.parity = (uint8_t)v;
            continue;
        }
        if (name == "stopBits") {
            long v = val.toInt();
            if (v < 1 || v > 2) { request->send(400, "text/plain", "bad stopBits (1..2)"); return; }
            cfg.stopBits = (uint8_t)v;
            continue;
        }
        if (name == "rxPin") {
            long v = val.toInt();
            if (!pinValid((int)v, false)) { request->send(400, "text/plain", "bad rxPin"); return; }
            cfg.rxPin = (int8_t)v;
            continue;
        }
        if (name == "txPin") {
            long v = val.toInt();
            if (!pinValid((int)v, true)) { request->send(400, "text/plain", "bad txPin"); return; }
            cfg.txPin = (int8_t)v;
            continue;
        }
        if (name == "tcpPort") {
            long v = val.toInt();
            if (v < 1 || v > 65535) { request->send(400, "text/plain", "bad tcpPort (1..65535)"); return; }
            cfg.tcpPort = (uint16_t)v;
            continue;
        }
        if (name == "clientTimeout") {
            long v = val.toInt();
            if (v < 0 || v > U2T_CLIENT_TIMEOUT_MAX) {
                request->send(400, "text/plain", "bad clientTimeout (0..86400)");
                return;
            }
            cfg.clientTimeout = (uint32_t)v;
            continue;
        }
    }
    if (cfg.rxPin == cfg.txPin) {
        request->send(400, "text/plain", "rxPin must differ from txPin");
        return;
    }

    _config = cfg;
    _cfgDirty = true;
    saveConfig();

    // Применение — в главном цикле: UART/сервер из async_tcp трогать нельзя.
    // Задачу ставим только при переходе флага false -> true (без дублей).
    if (!_pendingApply) {
        _pendingApply = true;
        SetTask(deferredApplyTask);
    }

    request->send(200, "text/plain", "OK");
}

void CLASS_MODULE_UART2TCP::handleKick(AsyncWebServerRequest *request) {
    DEBUGUART2TCP("%s\r\n", __FUNCTION__);
    requestKick();
    request->send(200, "text/plain", "OK");
}

void CLASS_MODULE_UART2TCP::handleWsToken(AsyncWebServerRequest *request) {
    tokenIssue();
    request->send(200, "text/plain", String(_wsToken));
}

// ============================================================
// Конфиг
// ============================================================
void CLASS_MODULE_UART2TCP::defaultConfig() {
    _config.enabled       = true;
    _config.baud          = U2T_BAUD_DEFAULT;
    _config.dataBits      = 8;
    _config.parity        = 0;
    _config.stopBits      = 1;
    _config.rxPin         = U2T_RX_PIN_DEFAULT;
    _config.txPin         = U2T_TX_PIN_DEFAULT;
    _config.tcpEnabled    = true;
    _config.tcpPort       = U2T_TCP_PORT_DEFAULT;
    _config.clientTimeout = U2T_CLIENT_TIMEOUT_DEFAULT;
    _cfgDirty = true;
}

bool CLASS_MODULE_UART2TCP::loadConfig() {
    DEBUGUART2TCP("%s\r\n", __FUNCTION__);
    JsonDocument doc;
    if (core_json.jsonFileLoadDoc(CONFIG_FILE_UART2TCP, doc) == false) { return false; }

    _config.enabled       = doc["enabled"]       | true;
    _config.baud          = doc["baud"]          | (uint32_t)U2T_BAUD_DEFAULT;
    _config.dataBits      = doc["dataBits"]      | 8;
    _config.parity        = doc["parity"]        | 0;
    _config.stopBits      = doc["stopBits"]      | 1;
    _config.rxPin         = doc["rxPin"]         | U2T_RX_PIN_DEFAULT;
    _config.txPin         = doc["txPin"]         | U2T_TX_PIN_DEFAULT;
    _config.tcpEnabled    = doc["tcpEnabled"]    | true;
    _config.tcpPort       = doc["tcpPort"]       | U2T_TCP_PORT_DEFAULT;
    _config.clientTimeout = doc["clientTimeout"] | (uint32_t)U2T_CLIENT_TIMEOUT_DEFAULT;

    // Защита от некорректных значений в файле.
    if (_config.baud < U2T_BAUD_MIN || _config.baud > U2T_BAUD_MAX) { _config.baud = U2T_BAUD_DEFAULT; }
    if (_config.dataBits < 5 || _config.dataBits > 8) { _config.dataBits = 8; }
    if (_config.parity > 2) { _config.parity = 0; }
    if (_config.stopBits < 1 || _config.stopBits > 2) { _config.stopBits = 1; }
    if (!pinValid(_config.rxPin, false)) { _config.rxPin = U2T_RX_PIN_DEFAULT; }
    if (!pinValid(_config.txPin, true))  { _config.txPin = U2T_TX_PIN_DEFAULT; }
    if (_config.rxPin == _config.txPin) {
        _config.rxPin = U2T_RX_PIN_DEFAULT;
        _config.txPin = U2T_TX_PIN_DEFAULT;
    }
    if (_config.tcpPort == 0) { _config.tcpPort = U2T_TCP_PORT_DEFAULT; }
    if (_config.clientTimeout > U2T_CLIENT_TIMEOUT_MAX) { _config.clientTimeout = U2T_CLIENT_TIMEOUT_DEFAULT; }

    DEBUGUART2TCP("baud: %u, format: %u%u%u, pins: %d/%d, tcp: %d port %u, timeout: %u\r\n",
                  (unsigned)_config.baud, _config.dataBits, _config.parity, _config.stopBits,
                  _config.rxPin, _config.txPin, _config.tcpEnabled,
                  (unsigned)_config.tcpPort, (unsigned)_config.clientTimeout);

    _cfgDirty = false;
    return true;
}

bool CLASS_MODULE_UART2TCP::saveConfig() {
    DEBUGUART2TCP("%s\r\n", __FUNCTION__);
    JsonDocument doc;
    core_json.jsonFileLoadDoc(CONFIG_FILE_UART2TCP, doc);

    doc["enabled"]       = _config.enabled;
    doc["baud"]          = _config.baud;
    doc["dataBits"]      = _config.dataBits;
    doc["parity"]        = _config.parity;
    doc["stopBits"]      = _config.stopBits;
    doc["rxPin"]         = _config.rxPin;
    doc["txPin"]         = _config.txPin;
    doc["tcpEnabled"]    = _config.tcpEnabled;
    doc["tcpPort"]       = _config.tcpPort;
    doc["clientTimeout"] = _config.clientTimeout;

    bool saved = core_json.jsonFileSaveDoc(CONFIG_FILE_UART2TCP, doc);
    if (saved) { _cfgDirty = false; }
    return saved;
}

// ============================================================
// Публичное API (часть, зависящая только от конфига)
// ============================================================
void CLASS_MODULE_UART2TCP::saveNow() {
    if (!_pendingSave) {
        _pendingSave = true;
        SetTask(deferredSaveTask);
    }
}

bool CLASS_MODULE_UART2TCP::saveConfigNow() {
    return saveConfig();
}

// ============================================================
// Версионные методы
// ============================================================
String CLASS_MODULE_UART2TCP::getVersionStr() {
    return String(MODULE_UART2TCP_VERSION);
}

String CLASS_MODULE_UART2TCP::getGeneratedTime() {
    return String(MODULE_UART2TCP_GENERATED_TIME);
}

String CLASS_MODULE_UART2TCP::getCommitDateStr() {
    return String(MODULE_UART2TCP_COMMIT_DATE_STR);
}

void CLASS_MODULE_UART2TCP::html_ver_get(AsyncWebServerRequest *request) {
    DEBUGUART2TCP("%s\r\n", __FUNCTION__);
    String values = "";
    values += "u2tversion|"  + getVersionStr()    + "|div\n";
    values += "u2tgentime|"  + getGeneratedTime() + "|div\n";
    values += "u2tgendate|"  + getCommitDateStr() + "|div\n";
    request->send(200, "text/plain", values);
}
