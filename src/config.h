#pragma once
// ---------------------------------------------------------------------------
// Board: WeMos/LOLIN32-style ESP32-WROOM-32 with on-board 0.96" SSD1306 OLED
// ---------------------------------------------------------------------------
#ifndef FW_VERSION
#define FW_VERSION "0.1.0"
#endif

// Panel UART (UART2). GPIO17 is not broken out on this board, so 25/26 are used.
// Wire through a BSS138 level shifter: panel TX -> PANEL_RX_PIN, panel RX <- PANEL_TX_PIN.
#define PANEL_RX_PIN 25
#define PANEL_TX_PIN 26
#define PANEL_BAUD 9600

// On-board OLED (SSD1306 128x64, I2C)
#define OLED_SDA_PIN 5
#define OLED_SCL_PIN 4
#define OLED_PAGE_MS 4000

// Limits
#define MAX_ZONES 32
#define MAX_PARTITIONS 2
#define MAX_PGMS 16
#define MAX_USERS_PANEL 32
#define MAX_APP_USERS 4
#define MAX_SESSIONS 8
#define MAX_WS_CLIENTS 3
#define EVENT_LOG_CAPACITY 2000
#define PACKET_RING_SIZE 200

// Timing
#define PANEL_REPLY_TIMEOUT_MS 1500
#define PANEL_POLL_INTERVAL_MS 1000      // one status block per interval
#define PANEL_RECONNECT_DELAY_MS 5000
#define PANEL_MAX_CONSECUTIVE_TIMEOUTS 5
#define SESSION_IDLE_SEC (12 * 3600)
#define TRUSTED_DEVICE_DAYS 30
#define LOGIN_TICKET_SEC 180
#define LOCKOUT_ATTEMPTS 5
#define LOCKOUT_SEC (15 * 60)
#define PIN_LOCK_ATTEMPTS 3
#define PIN_LOCK_SEC 60
#define PBKDF2_ITER_PASSWORD 10000
#define PBKDF2_ITER_PIN 2000

// Defaults (overridable in the web UI / NVS)
#define DEFAULT_HOSTNAME "paradox-panel"
#define DEFAULT_TZ "EET-2EEST,M3.5.0/3,M10.5.0/4"   // Europe/Athens
#define DEFAULT_NTP "pool.ntp.org"
#define DEFAULT_MQTT_BASE "paradox"
