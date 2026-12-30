// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Samuil Germanovich Arkanum (https://t.me/Arcanum7)
#include "core_web/FSWebServerLib.h"

#include <Arduino.h>
#include <stdio.h>
#include <string.h>

#include "module_uart2tcp.h"

#include "core_terminal/core_terminal.h"
#include "core_terminal/common_module.h"

// ============================================================
// Терминальные команды module_uart2tcp
//
// Одна команда верхнего уровня u2t. set меняет только RAM,
// apply перезапускает UART/сервер, save пишет конфиг на FS
// (правило apply/save). kick/stop/start управляют сеансом/мостом.
// ============================================================

static const char* const kU2tCommands[] = {
    "show", "set", "apply", "save", "kick", "stop", "start", nullptr
};

static const char kU2tHelp[] PROGMEM =
    "u2t - UART2 <-> TCP/WebSocket bridge (changes are not saved automatically)\r\n"
    "  u2t show                     config, session and counters\r\n"
    "  u2t set <field> <value>      apply value in RAM only\r\n"
    "      fields: baud 1..3750000\r\n"
    "              rxpin|txpin (rx != tx, no 1/3/6..11; tx not 34..39)\r\n"
    "              databits 5..8, parity 0..2 (none/even/odd), stopbits 1..2\r\n"
    "              port 1..65535, timeout 0..86400 s (0 = off)\r\n"
    "              enabled|tcpenabled on|off\r\n"
    "  u2t apply                    restart UART/TCP with current config\r\n"
    "  u2t save                     persist /config_uart2tcp.json\r\n"
    "  u2t kick                     drop active client session\r\n"
    "  u2t stop                     stop bridge until 'u2t start'\r\n"
    "  u2t start                    resume bridge\r\n"
    "  u2t help                     this help\r\n";

static const char* onOffText(bool on) {
    return on ? "on" : "off";
}

static const char* sessionText(U2tSession s) {
    if (s == U2T_SESSION_TCP) { return "tcp"; }
    if (s == U2T_SESSION_WS)  { return "ws"; }
    return "none";
}

// ------------------------------------------------ show
static void cmdShow() {
    Serial.printf("Enabled:   %s\r\n", onOffText(module_uart2tcp._config.enabled));
    Serial.printf("Baud:      %u\r\n", (unsigned)module_uart2tcp._config.baud);
    Serial.printf("Format:    %u%s%u\r\n",
                  module_uart2tcp._config.dataBits,
                  (module_uart2tcp._config.parity == 0) ? "N" :
                  ((module_uart2tcp._config.parity == 1) ? "E" : "O"),
                  module_uart2tcp._config.stopBits);
    Serial.printf("Pins:      RX %d / TX %d\r\n",
                  module_uart2tcp._config.rxPin, module_uart2tcp._config.txPin);
    Serial.printf("TCP:       %s, port %u\r\n",
                  onOffText(module_uart2tcp._config.tcpEnabled),
                  (unsigned)module_uart2tcp._config.tcpPort);
    Serial.printf("Timeout:   %u s\r\n", (unsigned)module_uart2tcp._config.clientTimeout);

    if (module_uart2tcp.isRunning()) {
        Serial.printf("Bridge:    running%s\r\n",
                      module_uart2tcp.isServerUp() ? "" : " (TCP server off)");
    } else {
        Serial.printf("Bridge:    stopped%s\r\n",
                      module_uart2tcp.wifiReadyGet() ? "" : " (no Wi-Fi)");
    }

    Serial.printf("Session:   %s\r\n", sessionText(module_uart2tcp.sessionGet()));
    if (module_uart2tcp.sessionGet() != U2T_SESSION_NONE) {
        Serial.printf("Client:    %s\r\n", module_uart2tcp.sessionIpGet().toString().c_str());
    }
    Serial.printf("RX bytes:  %u\r\n", (unsigned)module_uart2tcp.rxBytesGet());
    Serial.printf("TX bytes:  %u\r\n", (unsigned)module_uart2tcp.txBytesGet());
    Serial.printf("Dropped:   %u\r\n", (unsigned)module_uart2tcp.droppedGet());
    Serial.printf("Config:    %s\r\n", module_uart2tcp.configDirtyGet() ? "modified" : "saved");
}

// ------------------------------------------------ set
static void cmdSet() {
    char* field = term.getNext();
    if (field == nullptr) {
        Serial.println("Usage: u2t set <field> <value>");
        return;
    }
    String name  = String(field);
    String value = TerminalGetArgLine();
    long v = 0;

    if (name == "baud") {
        if (!ns_core_terminal::parseIntStrict(value, v, U2T_BAUD_MIN, U2T_BAUD_MAX)) {
            Serial.println("Usage: u2t set baud <1..3750000>");
            return;
        }
        module_uart2tcp._config.baud = (uint32_t)v;
        module_uart2tcp.setConfigDirty();
        Serial.printf("Baud: %u (not applied; u2t apply)\r\n", (unsigned)v);
        return;
    }

    if (name == "rxpin" || name == "txpin") {
        if (!ns_core_terminal::parseIntStrict(value, v, 0, 39)) {
            Serial.println("Usage: u2t set rxpin|txpin <GPIO>");
            return;
        }
        bool tx = (name == "txpin");
        if (!CLASS_MODULE_UART2TCP::pinValid((int)v, tx)) {
            Serial.println("Pin not allowed (1/3/6..11; tx also not 34..39).");
            return;
        }
        int8_t other = tx ? module_uart2tcp._config.rxPin : module_uart2tcp._config.txPin;
        if ((int8_t)v == other) {
            Serial.println("RX and TX pins must differ.");
            return;
        }
        if (tx) { module_uart2tcp._config.txPin = (int8_t)v; }
        else    { module_uart2tcp._config.rxPin = (int8_t)v; }
        module_uart2tcp.setConfigDirty();
        Serial.printf("%s: %d (not applied; u2t apply)\r\n", tx ? "TX pin" : "RX pin", (int)v);
        return;
    }

    if (name == "databits") {
        if (!ns_core_terminal::parseIntStrict(value, v, 5, 8)) {
            Serial.println("Usage: u2t set databits <5..8>");
            return;
        }
        module_uart2tcp._config.dataBits = (uint8_t)v;
        module_uart2tcp.setConfigDirty();
        Serial.printf("DataBits: %u (not applied; u2t apply)\r\n", (unsigned)v);
        return;
    }

    if (name == "parity") {
        if (!ns_core_terminal::parseIntStrict(value, v, 0, 2)) {
            Serial.println("Usage: u2t set parity <0..2> (0 none, 1 even, 2 odd)");
            return;
        }
        module_uart2tcp._config.parity = (uint8_t)v;
        module_uart2tcp.setConfigDirty();
        Serial.printf("Parity: %u (not applied; u2t apply)\r\n", (unsigned)v);
        return;
    }

    if (name == "stopbits") {
        if (!ns_core_terminal::parseIntStrict(value, v, 1, 2)) {
            Serial.println("Usage: u2t set stopbits <1..2>");
            return;
        }
        module_uart2tcp._config.stopBits = (uint8_t)v;
        module_uart2tcp.setConfigDirty();
        Serial.printf("StopBits: %u (not applied; u2t apply)\r\n", (unsigned)v);
        return;
    }

    if (name == "port") {
        if (!ns_core_terminal::parseIntStrict(value, v, 1, 65535)) {
            Serial.println("Usage: u2t set port <1..65535>");
            return;
        }
        module_uart2tcp._config.tcpPort = (uint16_t)v;
        module_uart2tcp.setConfigDirty();
        Serial.printf("TCP port: %u (not applied; u2t apply)\r\n", (unsigned)v);
        return;
    }

    if (name == "timeout") {
        if (!ns_core_terminal::parseIntStrict(value, v, 0, U2T_CLIENT_TIMEOUT_MAX)) {
            Serial.println("Usage: u2t set timeout <0..86400> (seconds, 0 = off)");
            return;
        }
        module_uart2tcp._config.clientTimeout = (uint32_t)v;
        module_uart2tcp.setConfigDirty();
        Serial.printf("Timeout: %u s (not applied; u2t apply)\r\n", (unsigned)v);
        return;
    }

    if (name == "enabled" || name == "tcpenabled") {
        bool on = false;
        if (!ns_core_terminal::parseOnOff(value, on)) {
            Serial.println("Usage: u2t set enabled|tcpenabled on|off");
            return;
        }
        if (name == "enabled") { module_uart2tcp._config.enabled = on; }
        else                   { module_uart2tcp._config.tcpEnabled = on; }
        module_uart2tcp.setConfigDirty();
        Serial.printf("%s: %s (not applied; u2t apply)\r\n",
                      (name == "enabled") ? "Enabled" : "TCP enabled", onOffText(on));
        return;
    }

    Serial.printf("Unknown u2t field '%s'. Type 'u2t help'.\r\n", name.c_str());
}

// ------------------------------------------------ apply / save
static void cmdApply() {
    module_uart2tcp.applyConfig();
    if (module_uart2tcp.isRunning()) {
        Serial.println("Applied.");
    } else {
        Serial.println("Not running (no Wi-Fi or disabled); config kept in RAM.");
    }
}

static void cmdSave() {
    if (module_uart2tcp.saveConfigNow()) {
        Serial.println("Saved.");
    } else {
        Serial.println("Save failed.");
    }
}

// ------------------------------------------------ kick / stop / start
static void cmdKick() {
    if (module_uart2tcp.sessionGet() == U2T_SESSION_NONE) {
        Serial.println("No active session.");
        return;
    }
    module_uart2tcp.kickNow();
    Serial.println("Session closed.");
}

static void cmdStop() {
    module_uart2tcp.stopBridge();
    Serial.println("Stopped (u2t start to resume).");
}

static void cmdStart() {
    module_uart2tcp.startBridge();
    if (module_uart2tcp.isRunning()) {
        Serial.println("Started.");
    } else {
        Serial.println("Enabled; will start when Wi-Fi is up.");
    }
}

// ------------------------------------------------ регистрация
void CLASS_MODULE_UART2TCP::terminalRegister() {
    TerminalRegisterModule("module_uart2tcp", "u2t", "UART2 <-> TCP/WebSocket bridge",
                           &CLASS_MODULE_UART2TCP::s_terminalCmd,
                           kU2tCommands, kU2tHelp, true);
}

void CLASS_MODULE_UART2TCP::s_terminalCmd() {
    char* sub = term.getNext();
    if (sub == nullptr || strcmp(sub, "help") == 0) {
        TerminalPrintText(kU2tHelp);
        return;
    }

    if (strcmp(sub, "show") == 0)  { cmdShow();  return; }
    if (strcmp(sub, "set") == 0)   { cmdSet();   return; }
    if (strcmp(sub, "apply") == 0) { cmdApply(); return; }
    if (strcmp(sub, "save") == 0)  { cmdSave();  return; }
    if (strcmp(sub, "kick") == 0)  { cmdKick();  return; }
    if (strcmp(sub, "stop") == 0)  { cmdStop();  return; }
    if (strcmp(sub, "start") == 0) { cmdStart(); return; }

    Serial.printf("Unknown u2t subcommand '%s'. Type 'u2t help'.\r\n", sub);
}
