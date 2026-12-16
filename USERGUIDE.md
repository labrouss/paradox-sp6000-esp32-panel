# Paradox Wi-Fi Operator Panel — User Guide

A browser-based operator panel for a Paradox SP/MG alarm, served by an ESP32 that
talks to the panel's serial port. It lets you see live status, arm/disarm, review
history and trigger counts, and manage users — over your LAN, with login + 2FA.

> This guide covers **operating** the panel. For wiring, building the firmware and
> flashing, see `README.md`.

---

## 1. At a glance

| Area | What it does |
|---|---|
| **Home** | Live partition status + arm / disarm |
| **Events** | History from the panel (alarms, arming, zones, troubles) |
| **Stats** | Per-sensor trigger counts, by day and month |
| **Settings → Zones** | Name zones, set logging rules, choose what shows on Home |
| **Settings → Security** | Your password, PIN, 2FA, recovery codes, sessions |
| **Settings → System** *(admin)* | Wi-Fi, time, MQTT, firmware updates, reboot |
| **Settings → Diagnostics** | Link health, device info, downloadable report |
| **Settings → Device log** *(admin)* | Live serial/debug output |

Two roles: **Operator** (everything except System and Device log) and **Admin**
(full access). The first account created is an Admin.

---

## 2. The on-board OLED

The small display rotates through four pages every few seconds. An **ALARM** overlay
takes over the whole screen when the panel is in alarm.

1. **Alarm** — current arm state (ARMED / STAY / SLEEP / DISARMED / NO LINK) and how many zones are open.
2. **Network** — Wi-Fi SSID, IP address, signal, HTTP/HTTPS, MQTT and live-client count.
3. **Panel link** — detected panel model + firmware, link state, RX/error counts, battery voltage.
4. **Device** — firmware version and device info.

During first-time setup this display also shows the **6-digit setup code** you need
to create the first account.

---

## 3. First-time setup

1. **Power the ESP32.** With no Wi-Fi configured it starts its own access point
   (shown on the OLED). Join it from a phone or laptop.
2. **Open the panel.** Browse to the address on the OLED (or `http(s)://paradox-panel.local`
   once it's on your LAN). The HTTPS build uses a self-signed certificate, so your
   browser will warn once — accept it to continue.
3. **Join your Wi-Fi.** On the setup screen, pick your network and enter the password.
   (Passwords with spaces are fine — type them exactly.) The device reboots onto your LAN.
4. **Create the admin account** using the **setup code shown on the OLED**:
   - Username (2–23 chars)
   - Password (**10+ characters**)
   - Operator PIN (**4–8 digits** — asked each time you arm/disarm)
5. **Set up 2FA.** Scan the QR code with any authenticator app (Google Authenticator,
   Aegis, 1Password…) and enter the 6-digit code to confirm. **The account isn't saved
   until this step succeeds.**
6. **Save your recovery codes.** Eight one-time codes are shown. Store them somewhere
   safe — they're the only way in if you lose your authenticator.

> The device clock must be set (via NTP) before 2FA can be confirmed. If it hasn't
> synced yet, give it a minute on the network, or use a recovery code.

---

## 4. Signing in

1. Enter username + password.
2. Enter your **6-digit authenticator code** (or tick *use a recovery code* and enter one).
3. Optionally **trust this device** — skips the 2FA step on this browser for 30 days.

**Lockouts (safety):** 5 wrong password/2FA attempts locks that account for 15
minutes; repeated failures also rate-limit your IP. A wrong **arming PIN** locks the
PIN for 1 minute after 3 tries. Sessions sign out automatically after 12 hours idle.

---

## 5. Home — status & arming

The Home card shows each partition's live state with a colour and a one-line summary
(*Ready to arm*, *Not ready · N zones open*, *Exit delay running*, *Entry delay —
disarm now*). Below it, the zones you chose to pin appear with Open / Closed / Alarm /
Bypassed chips. If the panel link is down it reads **NO LINK** and the buttons are disabled.

**Arming buttons** (each asks for your PIN):

| Button | Mode | Use |
|---|---|---|
| **Full arm** | Away | Everything armed |
| **Stay** | At home | Perimeter only |
| **Sleep** | Night | Night mode |
| **Disarm** | — | Turns the system off |

A confirmation toast appears once the command reaches the panel. The active mode is
highlighted.

---

## 6. Events

The panel's own history, newest first. Filter chips: **All, Alarms, Arming, Zones,
Troubles, Web**. "Load older" pages further back. Troubles (power loss, low battery,
comms failure, etc.) are detected and logged here as they change, not only shown live.

Which zone open/close events get recorded is controlled per zone — see Zones below.

---

## 7. Stats

Per-sensor trigger counts so you can see which sensors fire most. Each zone shows
totals by **day** and **month**, plus a "while armed" count. Export everything as CSV
from this screen for your own analysis.

---

## 8. Settings

The Settings screen is the hub; the sections below open from it.

### 8a. Zones & partitions
- **Name** each zone and assign a **room**.
- **Group:** Perimeter, Interior, or 24h.
- **History logging policy** per zone — how open/close events are recorded:
  - *Group default* — follow the group's normal rule (Interior logs only while armed; others always)
  - *Always* · *Armed* (only while armed) · *Full* (every event) · *Never*
- **Show on Home** — pin the zone to the Home card.
- **Partition names** and **PGM outputs** (name, latched vs pulse + pulse length,
  whether to show on Home) are configured here too.

> Perimeter sensors default to logging regardless of arm state; interior sensors
> default to logging only while armed. Override any zone with its own policy.

### 8b. Security & users
- **Add users** (up to 4). Each has a password, an arming PIN, and their own 2FA.
  A new user confirms their authenticator on first login; unconfirmed users are
  dropped on reboot.
- **Change password / PIN**, **regenerate recovery codes** (shows how many remain).
- **Sessions:** see active sessions, **sign out everywhere**, and **forget trusted
  devices**.
- You can't delete the last remaining admin.

### 8c. System *(admin only)*
- **Wi-Fi** — primary network plus an optional **fallback** network; the panel
  automatically fails over if the primary drops.
- **Hostname**, **time zone** and **NTP server** (defaults: `paradox-panel`,
  Europe/Athens, `pool.ntp.org`).
- **Panel login mode** — how the ESP authenticates to the alarm:
  - **PC password** — WinLoad-style installer password
  - **User PIN** — a keypad user code
  - **Auto** — tries both
  (If one method is rejected, switch modes here. A dedicated keypad user code for the
  ESP is the cleanest choice.)
- **MQTT** — optional publishing to a broker (host, port, credentials, base topic).
- **Sync panel clock**, **serial bridge** toggle, and **firmware updates** (see §9).
- **Reboot**.

### 8d. Diagnostics
Live link health and device info, auto-refreshing. From here you can:
- **Download a summary report** (`.txt`) — the one-file snapshot to share when asking for help.
- **Reconnect / reload** the panel link, **release** the serial port (for the bridge),
  and **clear alarm-in-memory**.

### 8e. Device log *(admin only)*
The device's live serial/debug output in the browser — useful for diagnosing link or
login issues. Pausable; downloadable as text.

### 8f. Telegram notifications
Push alarm events to your phone through a Telegram bot, choosing what to send per event type.

**1. Create the bot (one time):**
1. In Telegram, open a chat with **@BotFather**.
2. Send `/newbot` and follow the prompts — give it a name and a username ending in `bot`.
3. BotFather replies with a **bot token** (like `123456789:AAE…`). Copy it and treat it like a password.
4. Open a chat with your new bot and send it any message (e.g. `/start`) so it's allowed to message you back.

**2. Find your chat id:**
- **Personal chat:** message **@userinfobot** — it replies with your numeric **Id**.
- **Group:** add your bot to the group, then message **@RawDataBot** and use the group's `chat.id` (group ids are negative numbers).

**3. Set it up on the panel** (Settings → System → Telegram notifications):
1. Turn on **Send Telegram messages**.
2. Paste the **bot token** and **chat id**.
3. Choose what to send:
   - **Perimeter zones** (doors/windows) and **Interior zones** (motion): *Off*, *When armed*, or *Always*.
   - **Arm / disarm**, **Alarm / siren**, **Troubles**: on/off.
4. **Save settings**, then **Send test message** to confirm delivery end-to-end.

Notes:
- Zones are sorted into perimeter vs interior by their **group** (Settings → Zones) — set those correctly or the filters won't match.
- "When armed" sends only while the partition is armed (good for interior motion); "Always" sends regardless (good for perimeter doors).
- Messages are best-effort and sent only while Wi-Fi is up — they aren't queued while the device is offline.
- The token is stored securely, survives updates, and is never shown again (the field just reads "set"); leave it blank when saving to keep the existing one.

---

## 9. Updating firmware

Updates are uploaded from **Settings → System**. There are **two images**:

| File | What it updates | Max size |
|---|---|---|
| `firmware.bin` | The program itself | app slot (~1.75 MB) |
| `littlefs.bin` | The web UI files | 384 KB exactly |

Upload the firmware image, let it reboot, then the filesystem image if the UI changed.

**What survives an update:**

- ✅ **Kept across both updates:** zone names/rooms/groups, logging policies, PGM and
  partition names, Wi-Fi, users, 2FA and all system settings (stored in NVS).
- ⚠️ **Reset by a `littlefs.bin` update:** the event log and trigger counters (they
  live on the filesystem that image replaces).

> Upload **only** the two update images — never a full 4 MB flash image through the
> web updater; it's rejected as the wrong size. The device validates this for you.

---

## 10. Troubleshooting

| Symptom | Check |
|---|---|
| **NO LINK** on Home / OLED | Panel-link page on OLED and *Check J1 wiring*; verify serial wiring and that the ESP TX line sits near 3.3 V. Try **Reconnect** in Diagnostics. |
| **Panel auth failed** | Switch **Panel login mode** (System). User-PIN with a real keypad code is the most reliable; verify the code at the keypad. |
| **Blank screen on phone** | Hard-refresh; if it persists after a UI update, re-upload `littlefs.bin`. |
| **Can't confirm 2FA** | Device clock not synced — wait for NTP, check the authenticator phone's clock, or use a recovery code. |
| **Locked out** | Account lock clears in 15 min; PIN lock in 1 min. Use a recovery code if 2FA is lost. |
| **Zone names gone after update** | Fixed in v0.1.14+ (names now persist). On older firmware, re-enter once on the new version. |
| **Telegram test fails** | Check the token and chat id; message the bot once first so it can reply. The test shows Telegram's own error (e.g. "chat not found", "Unauthorized"). |
| **No Telegram messages arrive** | Confirm the per-category settings aren't *Off*, that zones have the right **group**, and that the device has Wi-Fi. |
| Anything else | Download the **Diagnostics summary** and the **Device log**. |

---

## 11. Quick reference

- **Address:** `http(s)://paradox-panel.local` or the IP on the OLED
- **Password:** 10+ characters · **PIN:** 4–8 digits · **2FA:** TOTP (SHA1, 6 digits, 30 s)
- **Recovery codes:** 8, one-time · **Trusted device:** 30 days · **Idle logout:** 12 h
- **Limits:** 4 app users · 32 zones · 2 partitions · 16 PGM outputs
- **Defaults:** hostname `paradox-panel` · TZ Europe/Athens · NTP `pool.ntp.org` · MQTT base `paradox`
