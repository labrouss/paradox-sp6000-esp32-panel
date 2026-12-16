# Paradox SP/MG operator panel — ESP32 firmware

Wi-Fi operator panel for a Paradox Spectra/Magellan alarm (built for an **SP6000, firmware 5.18**) running on a
**WeMos/LOLIN32-style ESP32-WROOM-32 board with the built-in 0.96" OLED**.

* Sign-in with password + **TOTP two-factor**, recovery codes, trusted devices, lockouts
* Arm (full / stay / sleep), disarm, bypass, clear alarm memory, outputs (PGM) — all behind your PIN
* Live zones and events over WebSocket (falls back to polling)
* Troubles (AC, battery, bell, telephone/central-station) logged to history and MQTT when they appear or clear, including ones already active at connect
* Event history with **per-zone logging policies** (always / armed / full only / never)
* **Trigger counters** per zone per hour/day/month, CSV export — counted whatever the logging policy
* Zones & partitions: names, rooms, groups, Home visibility (panel programming stays read-only)
* Diagnostics: link health, packet monitor, panel + ESP info, downloadable report
* **Device log** in the browser (Settings › Device log): live copy of the USB serial output, including a step-by-step account of the panel session, unusable bytes, echoes, Wi-Fi, MQTT and web events
* **Download summary** (Diagnostics): one text file summarizing device, network, panel, link health, zones, partitions, troubles, recent log and recent frames — the thing to share when asking for help
* OTA updates for firmware and web UI (need an authenticator code), MQTT push (no commands over MQTT)
* Fallback Wi-Fi: a second network (Settings › System) the ESP switches to automatically if the primary drops, via WiFiMulti
* OLED: rotating pages (alarm state, network, panel link, firmware/uptime), alarm override, first-run setup code

> **Status:** the protocol and crypto code is unit-tested on a PC and cross-checked byte-for-byte against PAI.
> The full firmware has **not been compiled yet** (the build sandbox could not download the ESP32 toolchain),
> so expect to fix a few compiler errors on the first `pio run`.

---

## 1. Wiring

![Wiring: SP6000 J1 serial to ESP32 with resistor level shifting](docs/wiring.png)

| Line | Parts | Purpose |
|---|---|---|
| Panel **Tx** → **GPIO25** (UART2 RX) | **R1 1 kΩ** in series + **R2 2 kΩ** from GPIO25 to GND | Divider: panel 5 V → ≈3.3 V (the ESP32 tolerates max ~3.6 V) |
| **GPIO26** (UART2 TX) → panel **Rx** | **R3 1 kΩ** in series | 3.3 V is read as high by the panel; the resistor protects the pin from the panel's internal pull-up |
| **GND** ↔ **GND** | wire | Required common ground |
| **AUX+** (~13.8 V) → **5V** | LM2596 buck set to 5.0 V | Optional; use USB power while testing |

* Only have 1 kΩ resistors? Use four: two in series form R2.
* **Measure J1 first** (panel powered, ESP not connected): GND beeps to BLK/COM, AUX+ ≈ 13.8 V, Tx/Rx ≈ 5 V idle. Pin order differs between panel models.
* Panel Tx idles at ~4 V instead of ~5 V? Use **3.3 kΩ** (or 3 × 1 kΩ) for R2. GPIO25 must read 2.5–3.6 V when idle; check it before connecting.
* No pull-ups are needed. GPIO25/26 are not boot-strapping pins. GPIO17 is not broken out on this board; GPIO4/5 drive the OLED.
* **Alternative:** a BSS138 bidirectional level-shifter module (HV = 5 V, LV = 3.3 V) replaces R1–R3.
* Never connect panel Tx or AUX+ directly to an ESP32 pin.

## 2. Build and first flash (Python)

```bash
pip install platformio esptool
cp src/secrets.example.h src/secrets.h          # Wi-Fi + panel PC password (optional)
tools/gen_cert.sh paradox-panel.local 192.168.20.40   # self-signed ECDSA cert for HTTPS
python tools/flash.py --port COM5               # builds firmware + web UI, flashes over USB
```

`flash.py` writes bootloader, partition table, firmware and the LittleFS image (web UI + certificate) in one go.
Add `--erase` to wipe users/settings, `--merge` to also produce one `build/full-image.bin`.

**No HTTPS?** If `esp_https_server` is missing from your Arduino core, build the plain-HTTP variant and put a
reverse proxy (Caddy/nginx) in front: `python tools/flash.py --port COM5 --env lolin32_oled_http`.

Later updates: **Settings › System › Update firmware / Update web UI** with `.pio/build/<env>/firmware.bin` or `littlefs.bin`.

### Building in GitHub Actions instead

Push this folder to a GitHub repository: `.github/workflows/build.yml` runs the host tests and builds both
variants (`lolin32_oled` with HTTPS, `lolin32_oled_http`) on every push. Download the artifact from the run's
summary page and flash it without installing PlatformIO:

```bash
pip install esptool
python tools/flash.py --port COM5 --bin-dir paradox-panel-lolin32_oled
```

Each artifact also has `full-image.bin` (one file at offset 0x0) for web flashers. Pushing a tag such as
`v0.1.0` attaches both variants to a GitHub Release. For HTTPS, add repository secrets `HTTPS_CERT_PEM` and
`HTTPS_KEY_PEM` (the contents of the files `tools/gen_cert.sh` creates); without them the image serves plain HTTP.
Keep the repository **private** if you ever bake a certificate or `secrets.h` into it.

## 3. First run

1. The OLED shows the device IP and a **6-digit setup code**. (No Wi-Fi configured? It starts an access point
   `ParadoxPanel-xxxx`; SSID, password and setup code are on the OLED.)
2. Open `https://<ip>` (accept the self-signed certificate), enter the setup code, create the admin
   (username, password ≥ 10 chars, 4–8 digit PIN).
3. Scan the QR code with an authenticator app, enter the code, **save the 8 recovery codes**.
4. Set the panel **PC password** (installer section 911, 4 hex digits; default `0000`) in Settings › System if it isn't in `secrets.h`.
5. The panel link comes up, names and zone definitions load from the panel (≈10 s).

## 4. Security model

| Layer | What it does |
|---|---|
| Transport | HTTPS on the ESP32 (self-signed, max ~3 browser connections) or HTTP behind your proxy. LAN/VPN only — never port-forward. |
| Panel login | Two methods, selectable in Settings › System: **PC password** (WinLoad-style, section [911]) or **user PIN** (keypad code, ParadoxMqtt32-style, needs no installer/PC password), plus **Auto** which tries both. |
| Sign-in | PBKDF2-SHA256 passwords, TOTP (RFC 6238, ±30 s, replay-protected), 8 single-use recovery codes, trusted-device cookie (30 days) |
| Lockout | 5 failures per account → 15 min; per-IP limit as well; PIN 3 tries → 60 s |
| Sessions | 128-bit random token, `HttpOnly; Secure; SameSite=Strict`, 12 h idle timeout, "sign out everywhere" |
| Commands | Every arm/disarm/bypass/output/reboot asks for the user's PIN (the serial port itself does not check user codes) |
| CSRF / XSS | Custom `X-PF` header on all POSTs, strict Content-Security-Policy, no inline scripts/styles, text-only rendering |
| Admin-only | System settings, users, OTA (+ authenticator code), releasing the serial port |
| MQTT | Publish only (state + events); no control topics |

## 4a. Panel login: PC password vs user PIN

The panel checks a credential before it accepts a serial session. Two schemes work on SP/MG:

| Mode | What it sends | When to use |
|---|---|---|
| **PC password** | Section [911] value, as WinLoad/PAI | You know the PC password |
| **User PIN** | A normal keypad user code, blank PC password (the ParadoxMqtt32 method) | You only have a user/master code — no installer access needed |
| **Auto** | Tries PC-password then user-PIN each cycle until one is accepted | You are not sure which your panel wants |

Set it in **Settings › System › Panel login**. The Device log shows which method is being tried and which one succeeds. A user PIN of `0000` is encoded as the panel expects (a `00`-`09` digit group becomes `0xA0`-`0xA9`).

## 5. Releasing the port for BabyWare / PAI

Settings › Release port: the ESP logs out of the panel for 15 min and becomes a **transparent serial-over-TCP
bridge on port 23**, accepting only your IP. Point a virtual COM port (e.g. HW VSP) or PAI (`IP_CONNECTION_BARE=True`)
at it. "Take the port back now" reconnects immediately.

## 5a. What survives an update

Zone names/rooms/groups, logging policies, PGM and partition names, Wi-Fi, users and all system settings live in **NVS** (a separate flash area), so they survive **both** a firmware update and a web-UI (`littlefs.bin`) update. The event log and trigger counters live on the LittleFS filesystem, so a **web-UI update resets those two** (names and settings are unaffected).

## 6. Logging policies and counters

* Alarms, tampers, arming/disarming, troubles and web actions are **always** logged.
* Zone open/close events follow the zone's policy: *always*, *armed* (any arm mode or entry delay), *full* (full arm only), *never*.
  The zone **group** sets the default (perimeter → always, interior → armed, 24 h → always).
* Counters count every zone *open/motion*, regardless of policy: 48 h hourly + 366 days daily, flushed to flash every 10 min.
* Up to 2000 events are kept on the device (ring buffer). MQTT `paradox/events` carries all of them for long-term storage.

## 7. Project layout

```
src/protocol.*     SP/MG 37-byte frames, status RAM decode (portable, unit-tested)
src/panel.*        UART session: handshake, label/definition load, polling, command queue, packet ring
src/auth.*         users, PBKDF2, TOTP, recovery codes, sessions, lockouts
src/web.*          esp_http(s)_server: REST API, WebSocket push, static UI, OTA
src/eventlog.*     2000-record ring file;  src/counters.*  trigger statistics
src/display.*      OLED pages;  src/mqtt_push.*  MQTT;  src/bridge.cpp  serial-over-TCP when released
web/               UI (vanilla JS, no CDN) → gzipped into data/www at build time
tools/             flash.py, gen_cert.sh, build_web.py;  test/  host unit tests
```

Run the host tests: `bash test/run_host_tests.sh` (expects the RFC 6238 vectors 287082, 081804, 050471, 005924, 279037, 353130).

## 8. Assumptions to verify on the real panel

* **Zone partition byte** in the zone definitions: base 0 or 1 is undocumented; the firmware treats it as 0-based if any enabled zone uses 0. Check *Diagnostics › Partition byte base* against your setup.
* **PGM status** (RAM block 7) is only read on panel firmware ≥ 6, so on fw 5.18 output on/off shows the last command, not the panel's state.
* Panic alarms are not offered (PAI supports them only on firmware ≥ 7.15).
* Do not upgrade a panel to firmware that encrypts the serial port (EVO ≥ 7.50 does; SP/MG 5.x does not).

## Credits

* Protocol layouts and event texts derived from **PAI — Paradox Alarm Interface** (github.com/ParadoxAlarmInterface/pai), Eclipse Public License 2.0.
* QR codes: **qrcode-generator** by Kazuhiko Arase, MIT licence.
