#include "telegram.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include "appconfig.h"
#include "devlog.h"

static QueueHandle_t tgQ = nullptr;

// Each queued message carries its own token/chat snapshot, so the sender task never
// touches sysCfg (which the web task may be rewriting).
struct TgItem {
  char text[200];
  char token[64];
  char chat[24];
};

bool telegramSend(const String& token, const String& chat, const String& text, String& err) {
  if (token.isEmpty() || chat.isEmpty()) {
    err = "Bot token or chat id not set";
    return false;
  }
  if (WiFi.status() != WL_CONNECTED) {
    err = "Wi-Fi not connected";
    return false;
  }
  WiFiClientSecure cs;
  cs.setInsecure();  // outbound notification only; skip certificate pinning
  HTTPClient http;
  http.setConnectTimeout(8000);
  http.setTimeout(8000);
  String url = "https://api.telegram.org/bot" + token + "/sendMessage";
  if (!http.begin(cs, url)) {
    err = "connection setup failed";
    return false;
  }
  http.addHeader("Content-Type", "application/json");
  JsonDocument d;
  d["chat_id"] = chat;
  d["text"] = text;
  String body;
  serializeJson(d, body);
  int code = http.POST(body);
  bool ok = (code == 200);
  if (!ok) {
    err = "HTTP " + String(code);
    if (code > 0) {
      JsonDocument e;
      if (!deserializeJson(e, http.getString()) && e["description"].is<const char*>()) err = (const char*)e["description"];
    } else {
      err = http.errorToString(code);
    }
  }
  http.end();
  return ok;
}

static void tgTask(void*) {
  TgItem it;
  for (;;) {
    if (xQueueReceive(tgQ, &it, portMAX_DELAY) == pdTRUE) {
      String err;
      if (!telegramSend(String(it.token), String(it.chat), String(it.text), err))
        devlog("Telegram: send failed: %s", err.c_str());
    }
  }
}

void telegramBegin() {
  if (tgQ) return;
  tgQ = xQueueCreate(8, sizeof(TgItem));
  xTaskCreatePinnedToCore(tgTask, "tg", 10240, nullptr, 1, nullptr, APP_CPU_NUM);
}

void telegramNotify(const String& text) {
  if (!tgQ || !sysCfg.tgEnabled || sysCfg.tgToken.isEmpty() || sysCfg.tgChat.isEmpty()) return;
  TgItem it{};
  strncpy(it.text, text.c_str(), sizeof(it.text) - 1);
  strncpy(it.token, sysCfg.tgToken.c_str(), sizeof(it.token) - 1);
  strncpy(it.chat, sysCfg.tgChat.c_str(), sizeof(it.chat) - 1);
  xQueueSend(tgQ, &it, 0);  // non-blocking; drop if the queue is full
}
