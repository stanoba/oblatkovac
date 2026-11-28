# Oblátkovač: ESP32 + Arduino Nano

Wafer maker controller made of two boards: an ESP32-C3 with a web interface and an
Arduino Nano that handles the inputs, the relay and the OLED. The original
Nano-only firmware in [`Software/`](../Software/) is unchanged and independent of
this project. Current firmware version: **0.2.0** (`include/firmware_version.h`).

- [Screenshots](#screenshots)
- [Responsibilities and safety behavior](#responsibilities-and-safety-behavior)
- [Web interface](#web-interface)
- [Login and security](#login-and-security)
- [Wi-Fi setup and device name](#wi-fi-setup-and-device-name)
- [OLED display and encoder](#oled-display-and-encoder)
- [Build and upload](#build-and-upload)
- [Configuration and stored data](#configuration-and-stored-data)
- [HTTP API](#http-api)
- [UART protocol](#uart-protocol)
- [Logging and troubleshooting](#logging-and-troubleshooting)

Hardware (schematic and PCB) is described in [`Hardware/`](../Hardware/), the
enclosure in [`3D-models/`](../3D-models/).

## Screenshots

All screenshots show made-up sample data.

**Dashboard**

<img src="img/dashboard.jpg" alt="Dashboard: header with quick bake settings, menu, SK/EN and theme switches; two rows of five status cards; temperature and baking history chart; system diagnostics and activity log" width="900">

**Dashboard, dark theme**

<img src="img/dashboard-dark.jpg" alt="The same dashboard in the dark theme" width="900">

**Settings**

<img src="img/settings.jpg" alt="Settings page: system actions, firmware upload, network and device identity, time synchronization and timezone, login switch with admin password, Save Settings button" width="700">

**Login** (shown only when login is enabled)

<img src="img/login.jpg" alt="Login card with user name, password with show/hide button, Sign In button, language and theme switches" width="320">

**Wi-Fi setup** (`/wifi`)

<img src="img/wifi.jpg" alt="Wi-Fi setup page with the current network, a list of scanned networks and fields for network name and password" width="700">

**OLED screens** (simulated from the firmware's fonts and layout, not photos)

<img src="img/oled.png" alt="Four OLED screens: normal view with temperature, set temperature, time and wafer count; ESP32 IP address; temperature sensor disconnected; ESP32 offline" width="536">

## Responsibilities and safety behavior

- `esp32c3` owns the application state, settings, bake timer, completed-bake
  counter, statistics, history, web interface, Wi-Fi setup, Prometheus metrics
  and OTA updates.
- `nano` is the I/O controller. It reads the thermistor, lid sensor, encoder and
  buttons, drives the relay, buzzer and LEDs and renders the OLED. It regulates
  the temperature itself (hysteresis 0.5 °C).

The Nano switches the heater off immediately:

- on a local STOP (the button disables the relay without waiting for the ESP32),
- when the sensor reading is invalid (below 1 °C or above 250 °C),
- when it receives no valid command from the ESP32 for 2 seconds. A new, explicit
  start is then required; while disconnected the button can only stop.

The buzzer beeps for 1 second the first time the setpoint is reached during a run
(it rearms after STOP) and again when the bake time expires.

LEDs: red while the relay is on, green while running with the relay off, blue when
idle, on a sensor fault or without the ESP32 link.

### Bake timer

- The countdown starts when the lid is closed **and** the set temperature has been
  reached during the current run. The Nano reports a lid change immediately, so the
  running countdown appears on the display within roughly half a second.
- The remaining time is shown rounded down to whole seconds: it drops as soon as
  the bake starts and reads `0` during the last second. The beep comes after the
  full set time, and then the overtime counts up (`+ N s`).
- Opening the lid during the countdown resets it; opening after expiry completes
  the bake and increments the counter.
- A changed bake time applies to the running bake: if the new time has already
  elapsed the bake ends at once, if it is longer the countdown continues. A change
  made with the encoder is sent when editing ends; a change from the web applies
  when saved.
- Opening the lid does not reject START or interlock the heater.

## Web interface

The pages are served by the ESP32 itself and need no cloud or internet access.
Every page has the same footer (firmware version, build time, page load time). The
header has the **Dashboard** and **Settings** menu, the SK/EN language switch and
the light/dark/automatic theme switch; it adapts to narrow phone screens.

### Dashboard

- Quick settings in the header: temperature, bake time, **Save** and **Start/Stop**.
- Two rows of five cards:
  - temperature, set temperature, heater, lid, timer;
  - temperature deviation, average bake time, average lid-open time, estimated
    wafers per hour, wafers.
- **Temperature deviation** shows the largest overshoot (▲) and undershoot (▼)
  against the set temperature within the selected chart range. The browser
  computes it from the history samples: only while a run is active and only after
  the setpoint has been reached within that range; it starts again after STOP or a
  setpoint change. Temperature drops while the lid is open are included. The
  average deviation is in the tooltip. History has one sample every 10 seconds,
  so very short peaks can be missed.
- History chart (15 min, 30 min, 1 h, 2 h, 3 h): actual temperature with a filled
  area, set temperature, heater/ready state and the lid (open/closed).
- System diagnostics and a 100-entry activity log. The **Encoder** field shows `—`
  (not editing), `TEMPERATURE` or `TIME`.
- **Lost connection:** if the ESP32 does not answer (about 4 seconds), all cards
  show `N/A`, a "Disconnected" notice appears and the quick controls are
  disabled. If only the Nano is offline, the values coming from it show `N/A`;
  the set temperature and statistics stay.

### Settings

- System actions: reconfigure Wi-Fi, restart, forget Wi-Fi, factory reset.
- **Firmware update (OTA):** choose a `.bin` file and upload it from this page.
- Network and device identity: hostname, DHCP or static IP.
- Time: NTP on/off and server, timezone, 12/24-hour format, "sync now".
- Web and API security: one **Require login (web UI and OTA)** checkbox and the
  admin password.
- One **Save Settings** button at the bottom saves everything. The device restarts
  only if the network, login or password changed.

The language is switched in the header (there is no selector in Settings). The
default is English; the choice is stored on the ESP32. Translations are in
`include/languages/`, one header per language.

## Login and security

Login is **disabled by default**. While it is disabled, anyone on the network can
control the appliance **and upload firmware**.

When enabled, the single password (user `admin`, at least 8 characters) protects
the web pages, the API, browser firmware upload and ArduinoOTA.

- Browsers get an HTML login page. A session lasts up to 12 hours, ends when the
  device restarts and can be ended with the logout button in the header. The
  cookie is `HttpOnly` and `SameSite=Strict`; up to four sessions are kept.
- Scripts can use HTTP Basic authentication, for example
  `curl -u admin:PASSWORD http://HOSTNAME.local/api/status`.
- After a failed login the next attempt is refused for 1 second, from the fifth
  failure on for 30 seconds.
- The Settings page loads the saved password so it can be revealed with the eye
  button, but only while login is enabled and for a signed-in client.
- Everything is **plain HTTP**: passwords and cookies are not encrypted on the
  network.

Public even with login enabled: `/metrics`, `/api/version`, `/api/translations`,
`/api/language` (including changing the language), the favicon, `/login` and
`/logout`. While the setup network is active, `/wifi`, the network scan and saving
Wi-Fi credentials are open too.

## Wi-Fi setup and device name

If no Wi-Fi is saved, or the saved network cannot be joined within 15 seconds
(also after a connection is lost), the ESP32 starts the setup network
`Oblatkovac-Setup-XXXX`. It is an **open** network with a captive portal at
`192.168.4.1`. The `/wifi` page scans for networks, saves the credentials and
restarts the device.

The default hostname is `oblatkovac-xxxx`, reachable as
`http://oblatkovac-xxxx.local`. `XXXX` / `xxxx` are the last four hexadecimal
characters of the MAC address. A hostname entered in Settings is kept; a saved
copy of the old automatic name is replaced by the new default.

## OLED display and encoder

The 128×64 SH1106 OLED is connected to the Nano.

| Screen | Content |
|---|---|
| Normal | Thermometer icon with the measured temperature (large), `Set NNN °C`, flame icon while heating, clock icon with the set/remaining/over time, wafer counter `#N` |
| `TEMP SENSOR / DISCONNECTED / HEATER OFF` | Sensor reading out of range; blinking warning triangle. Highest priority |
| `Connecting...` | First 3 seconds after power-up while there is no ESP32 link yet |
| `ESP32 OFFLINE / HEATER OFF` | ESP32 link lost; also shows the current temperature |
| `ESP32 IP` | Address of the ESP32, see below |

Encoder button:

- **Short press** (released within 1 s) cycles: not editing → temperature → time →
  not editing. The edited value blinks; turn to change it. Editing ends after
  10 seconds without input. While the time is edited, the set time is shown even
  during a countdown.
- **Hold for 3 s** shows the ESP32 IP address for 5 seconds without changing the
  edit mode; another press closes it. It shows the network address, or
  `192.168.4.1` with `Wi-Fi setup AP` while only the setup network is available,
  or `No IP` while the ESP32 is still trying to connect.

## Build and upload

Run PlatformIO from this folder. Replace `COMx` with the port of the board.

```
pio run -e esp32c3 -t upload --upload-port COMx
pio run -e nano -t upload --upload-port COMx
pio run -e nano_oldbootloader -t upload --upload-port COMx
```

Use `nano_oldbootloader` for Nano clones with the old 57600-baud bootloader.
`pio run` builds the default targets (`esp32c3` and `nano`) without uploading.
Flash both boards when the UART protocol changes. Nano memory is limited: check
the flash usage printed by the build.

USB uploads to the ESP32-C3 use the native USB reset sequence before flashing and
a watchdog reset afterwards (esptool 4.9.0 is pinned for this).

**Over the air** (ESP32 only), either:

- upload `.pio/build/esp32c3/firmware.bin` on the Settings page, or
- set the environment variables `ESP32_OTA_HOST` and `ESP32_OTA_PASSWORD` and run
  `pio run -e esp32c3_ota -t upload`.

ArduinoOTA runs only while the ESP32 is connected to a Wi-Fi network. The
partition table has two OTA application slots.

Bench-check the UART link, thermostat and STOP behavior with the heater load
disconnected before using the appliance. Flash the Nano first on a new
installation so the ESP32 can import its EEPROM settings.

## Configuration and stored data

`include/shared_config.h` is shared by both firmware targets:

| Setting | Value |
|---|---|
| Temperature default / range | 134 °C, 100–180 °C |
| Bake time default / range | 30 s, 10–90 s |
| `WAFFLE_ENCODER_EDIT_TIMEOUT_MS` | 10 000 ms |
| `WAFFLE_BUZZER_BEEP_MS` | 1 000 ms |
| `WAFFLE_DEBUG` | 0 (see logging) |
| `WAFFLE_DEBUG_TIMING` | 0 (see logging) |

- ESP32 NVS stores Wi-Fi credentials, set temperature and time, language, network
  and time settings, the login switch and the password.
- On first start without saved settings, the ESP32 imports temperature and time
  from the Nano's EEPROM; afterwards the ESP32 is authoritative.
- Kept only in ESP32 RAM and lost on restart or OTA update: the completed-bake
  counter, 3 hours of temperature history (one sample every 10 s), heater events,
  the activity log, login sessions and the statistics (average bake duration
  including overtime, average lid-open time, wafers per hour from the last 10
  intervals between bakes).

## HTTP API

POST bodies are `application/x-www-form-urlencoded`, except the firmware upload.
"Login" means a session or Basic authentication is needed when login is enabled.

| Method and path | Purpose | Access |
|---|---|---|
| `GET /`, `/settings` | Web interface | login |
| `GET /wifi` | Wi-Fi setup page | login; open in setup mode |
| `POST /savewifi` (`ssid`, `pass`) | Save Wi-Fi and restart | login; open in setup mode |
| `GET /api/wifi-scan` (`start=1`) | Scan for networks | login; open in setup mode |
| `GET /api/status`, `/api/history`, `/api/events` | Dashboard data | login |
| `POST /api/control` (`cmd=RUN` or `STOP`) | Start or stop; GET returns 405 | login |
| `POST /api/settings` (`target`, `duration`) | Bake settings | login |
| `POST /api/save-settings` | All Settings page values | login |
| `GET /api/password` | Saved password (empty while login is off) | login |
| `POST /api/time-sync` | Synchronize time now | login |
| `POST /api/reconfigure-wifi`, `/api/restart`, `/api/wifi/forget`, `/api/factory-reset` | System actions | login |
| `POST /update` (multipart field `firmware`) | Firmware upload; `GET` redirects to Settings | login |
| `GET /login`, `POST /login` (`username`, `password`), `GET /logout` | Sessions | public |
| `GET /api/version` | Version, build time, whether login is on | public |
| `GET`/`POST /api/language` (`language=sk` or `en`) | UI language | public |
| `GET /api/translations?lang=sk` | UI strings | public |
| `GET /metrics` | Prometheus text format 0.0.4, no credentials | public |
| `GET /favicon.svg`, `/favicon.ico` | Icon | public |

## UART protocol

9600 baud, 8N1. ESP32-C3 RX/TX are GPIO1/GPIO3; the Nano uses SoftwareSerial on
D11 (RX) and D12 (TX). Connect through a level shifter (HV 5 V, LV 3.3 V) with a
common ground.

Each line is `payload*XX`, where `XX` is a CRC-8 (polynomial `0x07`) of the
payload in hexadecimal. `seq` increases with every message; stale commands are
discarded and never replayed.

ESP32 → Nano:

```
CMD,seq,HELLO
CMD,seq,SET,target,duration
CMD,seq,STATE,target,duration,run,count,remaining,overtime,mode,ip
```

- `mode`: 0 idle, 1 countdown, 2 overtime.
- `ip`: eight hex digits, first octet first (`C0A80164` = 192.168.1.100),
  prefixed with `P` for the setup network, or `0` when there is no address. A Nano
  that does not know this field ignores it.

`STATE` is sent every 500 ms, and earlier (at least 200 ms after the previous
message) when the lid moves or the countdown value changes. After boot or a lost
link the ESP32 starts with `HELLO`.

Nano → ESP32:

```
ACK,seq,OK|ERR
IO,seq,temperature,lidClosed,heater,sensorFault,editMode,lidOpenSeconds,link,target,duration
EV,seq,START
EV,seq,STOP
EV,seq,SET,target,duration
```

- `temperature` has one decimal; `-1.0` means no valid reading.
- `editMode`: 0 not editing, 1 temperature, 2 time.

The Nano answers every command with `ACK`, pending events and `IO`. It also sends
`IO` on its own when the lid changes, unless a command is arriving at that moment
(SoftwareSerial cannot receive while sending).

## Logging and troubleshooting

Both boards log to USB serial at 115200 baud: boot, Wi-Fi, link, relay, user
actions and errors. The ESP32-C3 uses native USB, so messages printed before the
monitor is opened can be missed.

```
pio device monitor -p COMx -b 115200
```

In `include/shared_config.h`:

- `WAFFLE_DEBUG 1` adds every UART frame (`[ESP TX]`, `[ESP RX]`, `[Nano RX]`,
  `[Nano] Accepted STATE`).
- `WAFFLE_DEBUG_TIMING 1` adds `[T] <millis> <event> <value>` lines for measuring
  the delay from the lid sensor to the countdown on the display.

Set both back to 0 and reflash after debugging.

| Symptom | Check |
|---|---|
| `ESP32 OFFLINE` on the OLED or Nano shown offline on the web | Wiring and level shifter, common ground, both boards flashed |
| `TEMP SENSOR DISCONNECTED` | Thermistor and its connector |
| Countdown does not start | The set temperature must be reached and the lid closed during a run |
| Web page not found by name | Hold the encoder button for 3 s to read the IP address |
| Forgotten password | Erasing the ESP32 flash removes all stored settings (`pio run -e esp32c3 -t erase`), then upload again |

## License

See [`LICENSE`](../LICENSE) in the repository root.
