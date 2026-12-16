#pragma once
#include <Arduino.h>

// Telegram Bot API notifications. Sending happens on a dedicated task so a blocking
// TLS request never stalls the panel loop or the web server.
void telegramBegin();                     // create the queue + sender task
void telegramNotify(const String& text);  // async, best-effort (no-op if disabled/unconfigured/queue full)
bool telegramSend(const String& token, const String& chat, const String& text, String& err);  // synchronous (for the test button)
