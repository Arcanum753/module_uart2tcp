// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Samuil Germanovich Arkanum (https://t.me/Arcanum7)
#if !defined(_MODULE_UART2TCP_ENGINE_h)
#define _MODULE_UART2TCP_ENGINE_h

// ============================================================
// module_uart2tcp_engine.h — интерфейс исполнительной части:
// gate-обработчик WebSocket-upgrade (реализация в engine.cpp).
// Регистрируется через addHandler СТРОГО ДО AsyncWebSocket.
// ============================================================

#include "core_web/FSWebServerLib.h"

// Браузер не шлёт digest-auth в WS handshake, поэтому доступ к
// /uart2tcp/ws защищён одноразовым токеном (GET /uart2tcp/wstoken).
// Gate перехватывает upgrade с невалидным токеном и сам отдаёт 403;
// валидный запрос пропускает в AsyncWebSocket. Занятость/остановку
// моста решает WS_EVT_CONNECT (close-код виден странице, тело 403 — нет).
class U2tWsGate : public AsyncWebHandler {
public:
    U2tWsGate();
    bool canHandle(AsyncWebServerRequest *request) override;
    void handleRequest(AsyncWebServerRequest *request) override;
};

#endif // _MODULE_UART2TCP_ENGINE_h
