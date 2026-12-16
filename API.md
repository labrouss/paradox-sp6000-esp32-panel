# Paradox Wi-Fi Operator Panel — HTTP API

The ESP32 serves a JSON REST API plus a WebSocket for live push. This is the same API
the built-in web UI uses.

## Calling model

- **Base URL:** `http(s)://paradox-panel.local` (or the device IP). The HTTPS build
  uses a self-signed certificate.
- **Format:** request bodies are JSON (`Content-Type: application/json`); responses are
  JSON. Success is `{"ok":true}` or a data object; errors are `{"error":"message"}`
  with an HTTP status.
- **Session:** `POST /api/login` (+ `/api/login/2fa`) sets an `sid` cookie
  (HttpOnly, SameSite=Strict). Send it on every later call (`credentials: same-origin`,
  or `curl --cookie`). A trusted device also gets a `tdev` cookie.
- **CSRF guard:** **every POST must send header `X-PF: 1`.** GET requests don't need it. (Browsers that send `Sec-Fetch-Site: same-origin`/`same-site` are also accepted, so the UI keeps working behind a reverse proxy that strips `X-PF` — but scripted clients should always send `X-PF: 1`.)
- **PIN step-up:** command endpoints (arm, bypass, PGM, reboot, etc.) require your
  arming PIN in the body as `"pin"`.
- **Roles:** endpoints marked *admin* return `403` for operators.

### Status codes
`200` ok · `400` bad request · `401` not signed in / bad login · `403` missing `X-PF`,
wrong PIN, or admin-only · `409` setup already done · `423` locked out · `502` panel
refused the command · `503` panel offline · `504` no reply from panel.

Command endpoints (`/api/arm`, `/api/bypass`, `/api/pgm`, `/api/clear-memory`) are
**synchronous**: the response waits for the panel to actually accept (`200`), refuse
(`502`), or stop answering (`503`/`504`) — it is not a fire-and-forget acknowledgement.

---

## Reading (GET)

| Endpoint | Auth | Returns |
|---|---|---|
| `/api/state` | session | Full live snapshot: partitions, zones, link state, troubles |
| `/api/me` | session | Current user + state |
| `/api/events?cat=&before=&limit=` | session | History. `cat` ∈ `alarm,arm,zone,trouble,system,web`; `before`=epoch (paging); `limit` 1–100 (default 50) |
| `/api/stats` | session | Per-zone trigger counts (day/month, while-armed) |
| `/api/stats.csv` | session | Same, as CSV download |
| `/api/config` | session | Zone / partition / PGM configuration |
| `/api/diag` | session | Link health, counters, device info |
| `/api/diag/summary.txt` | session | One-file text report (support snapshot) |
| `/api/log?after=` | admin | Device log lines since seq `after` |
| `/api/log.txt` | admin | Device log as a text download |
| `/api/security` | session | Active sessions, recovery codes left, trusted devices |
| `/api/system` | admin | System config (Wi-Fi, time, MQTT, login mode…) |
| `/api/setup/scan` | first-run | Wi-Fi scan results |

---

## Commands (POST — need `X-PF: 1`)

**Alarm (session + `pin`):**

| Endpoint | Body |
|---|---|
| `/api/arm` | `{ "partition":1, "mode":"full\|stay\|sleep\|force\|disarm", "pin":"…" }` |
| `/api/bypass` | `{ "zone":5, "pin":"…" }` (zone must be bypassable) |
| `/api/clear-memory` | `{ "partition":1, "pin":"…" }` |
| `/api/pgm` | `{ "pgm":1, "on":true, "pin":"…" }` |

**Panel link:**

| Endpoint | Auth | Body |
|---|---|---|
| `/api/panel/reconnect` | session + pin | `{ "pin":"…" }` |
| `/api/panel/reload` | session | `{}` (reloads zone/PGM labels from panel) |
| `/api/panel/release` | admin + pin | `{ "minutes":15, "pin":"…" }` → `{ bridgePort:23, minutes }` — frees the serial port for a raw TCP bridge |

**Configuration (admin):**

| Endpoint | Body |
|---|---|
| `/api/config/zone` | `{ "id":1, "name":"…", "room":"…", "group":"perimeter\|interior\|24h", "home":true, "policy":"group\|always\|armed\|full\|never" }` (all but `id` optional) |
| `/api/config/partition` | `{ "id":1, "name":"…" }` |
| `/api/config/pgm` | `{ "id":1, "name":"…", "pulse":true, "pulseSec":2, "show":false }` |
| `/api/system` | admin + `pin`. Any of: `ssid, wifiPass, ssid2, wifiPass2, hostname, tz, ntp, mqttEnabled, mqttHost, mqttPort, mqttUser, mqttPass, mqttBase, syncPanelClock, bridgeAllowed, loginMode (0=PC pw,1=User PIN,2=Auto), pcPassword`, and Telegram: `tgEnabled, tgToken, tgChat, tgPerim (0/1/2), tgInterior (0/1/2), tgArm, tgAlarm, tgTrouble`. Returns `{ ok, reboot }` |
| `/api/telegram/test` | admin. `{ "token":"…", "chat":"…" }` (both optional — falls back to saved). Sends a test message synchronously; `200` on success, `502` + Telegram's error otherwise |
| `/api/system/reboot` | `{ "pin":"…" }` |
| `/api/log/clear` | admin, `{}` |

**Security (session):**

| Endpoint | Body |
|---|---|
| `/api/security/password` | `{ "old":"…", "new":"…" }` |
| `/api/security/pin` | `{ "newPin":"1234", "pin":"…" }` |
| `/api/security/recovery` | `{ "pin":"…" }` → `{ recovery:[…] }` |
| `/api/security/logout-all` | `{ "everyone":true }` (admin; omit to sign out just yourself) |
| `/api/security/forget-devices` | `{}` |

**Users (admin):**

| Endpoint | Body |
|---|---|
| `/api/users/add` | `{ "user":"…", "pass":"…", "userPin":"1234", "role":"operator\|admin", "pin":"…" }` → `{ secret, uri, idx }` (enrol the `uri` in an authenticator) |
| `/api/users/confirm` | `{ "idx":1, "code":"123456" }` → `{ recovery:[…] }` |
| `/api/users/delete` | `{ "idx":1, "pin":"…" }` |

**Session:**

| Endpoint | Body |
|---|---|
| `/api/login` | `{ "user":"…", "pass":"…" }` → `{ next:"totp", ticket }` **or** sets `sid` if the device is trusted |
| `/api/login/2fa` | `{ "ticket":"…", "code":"123456", "recovery":false, "trust":false }` → sets `sid` (+`tdev` if `trust`) |
| `/api/logout` | `{}` |

**First-run setup** (no session; only until an admin exists):
`/api/setup/time` `{epoch}` · `/api/setup/wifi` `{code,ssid,pass}` ·
`/api/setup/admin` `{code,user,pass,pin}` → `{secret,uri,idx}` ·
`/api/setup/confirm` `{code}` → `{recovery:[…]}`. The `code` is the 6-digit value on the OLED.

**Firmware update — `POST /api/ota`** (session). Not JSON: send the raw `.bin` as the
body with `Content-Type: application/octet-stream` and headers
`X-PF: 1`, `X-TOTP: <current 2FA code>`, and `X-Target: fs` for the web-UI image
(`littlefs.bin`) — omit `X-Target` (or any non-`fs` value) for `firmware.bin`.

---

## Live updates — WebSocket `/ws`

Connect (GET upgrade) with the `sid` cookie. The server pushes state changes and new
events as JSON as they happen — the UI uses this for the live Home and Events screens.

---

## Examples

**Sign in, then arm (curl):**
```bash
# 1) password -> get ticket
curl -k -c jar.txt -H 'X-PF: 1' -H 'Content-Type: application/json' \
     -d '{"user":"alice","pass":"your-password"}' \
     https://paradox-panel.local/api/login

# 2) 2FA -> sets the sid cookie in jar.txt
curl -k -b jar.txt -c jar.txt -H 'X-PF: 1' -H 'Content-Type: application/json' \
     -d '{"ticket":"<ticket-from-step-1>","code":"123456"}' \
     https://paradox-panel.local/api/login/2fa

# 3) full-arm partition 1 (PIN required)
curl -k -b jar.txt -H 'X-PF: 1' -H 'Content-Type: application/json' \
     -d '{"partition":1,"mode":"full","pin":"1234"}' \
     https://paradox-panel.local/api/arm
```

**Read live state (browser, already signed in):**
```js
const r = await fetch('/api/state', { credentials: 'same-origin' });
const state = await r.json();
```
