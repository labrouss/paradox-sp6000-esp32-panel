#pragma once
#include <Arduino.h>

#include "eventlog.h"

void webBegin();
void webLoop();                       // pushes state changes to WebSocket clients (call from loop task)
bool webIsHttps();
int webClientCount();
void webPushEvent(const LogRec& r, bool stored);
void webPushToast(const String& kind, const String& text);

// Implemented in main.cpp
void requestPgmPulse(uint8_t pgm, uint8_t seconds);
void requestReboot(uint32_t delayMs);
String deviceStatusLine();
String wifiLastError();
