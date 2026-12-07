# Oblátkovač: ESP32 + Arduino Nano

Wafer maker controller made of two boards: an ESP32-C3 with a web interface and an
Arduino Nano that handles the inputs, the relay and the OLED. The original
Nano-only firmware in [`Software/`](../Software/) is unchanged and independent of
this project. Current firmware version: **0.4.0** (`include/firmware_version.h`).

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

A two-page A4 user guide for operating the wafer maker is in [`docs/`](docs/):
[English](docs/oblatkovac-guide-en.pdf), [Slovak](docs/oblatkovac-guide-sk.pdf)
(rebuilt with `python tools/build_manual.py`).

Hardware (schematic and PCB) is described in [`Hardware/`](../Hardware/), the
enclosure in [`3D-models/`](../3D-models/).

## Screenshots

All screenshots show made-up sample data (network `HomeWiFi`, IP `192.168.1.50`, 148 wafers).

**Dashboard**

<img src="docs/img/dashboard.jpg" alt="Dashboard: header with logo, menu, language and theme switches; main card with arc thermometer, bake timer and quick settings; six cards ending with energy; temperature chart; baking statistics; system diagnostics and activity log" width="900">

**Dashboard, dark theme**

<img src="docs/img/dashboard-dark.jpg" alt="The same dashboard in the dark theme" width="900">

**Mobile view** (light and dark theme)

<img src="docs/img/dashboard-mobile.jpg" alt="Dashboard on a phone screen, light theme" width="300"> <img src="docs/img/dashboard-mobile-dark.jpg" alt="Dashboard on a phone screen, dark theme" width="300">

**Settings**

<img src="docs/img/settings.jpg" alt="Settings page: network and identity, login with admin user name and password, time synchronization with last sync, firmware upload, heating and protection, system actions with links to the API and metrics, Save Settings button" width="700">

**Settings, dark theme**

<img src="docs/img/settings-dark.jpg" alt="Settings page in the dark theme" width="700">

**Login** (shown only when login is enabled)

<img src="docs/img/login.jpg" alt="Login card with logo, user name, password with show/hide button, Sign In button, language and theme switches" width="600">

**Wi-Fi setup** (`/wifi`)

<img src="docs/img/wifi.jpg" alt="Wi-Fi setup page with the list of scanned networks and fields for network name and password" width="700">

**OLED screens** (simulated from the firmware's fonts and layout, not photos)

<img src="docs/img/oled.png" alt="Four OLED screens: normal view with temperature, set temperature, time and wafer count; ESP32 IP address; temperature sensor disconnected; ESP32 offline" width="536">

## Responsibilities and safety behavior

- `esp32c3` owns the application state, settings, bake timer, completed-bake
  counter, statistics, history, web interface, Wi-Fi setup, Prometheus metrics
  and OTA updates.
- `nano` is the I/O controller. It reads the thermistor, lid sensor, encoder and
  buttons, drives the relay, buzzer and LEDs and renders the OLED. It regulates
  the temperature itself: it switches within ±0.5 °C of the set temperature on
  the temperature predicted from its trend (Settings: *Temperature prediction*,
  64 s by default, 0 = plain hysteresis on the measured temperature), and never
  heats 3 °C or more above the set temperature. To choose the value for your
  sensor placement see [docs/ANALYZE_EXPORT.md](docs/ANALYZE_EXPORT.md).

The Nano switches the heater off immediately:

- on a local STOP (the button disables the relay without waiting for the ESP32),
- when the sensor reading is invalid (below 1 °C or above 250 °C),
- when it receives no valid command from the ESP32 for 2 seconds. A new, explicit
  start is then required; while disconnected the button can only stop.

The buzzer tells the events apart by rhythm (it is an active buzzer with a fixed
pitch):

| Event | Signal |
| --- | --- |
| Setpoint reached for the first time during a run (rearms after STOP; raising the setpoint during a run does not repeat it) | 2 short |
| Bake time expired | 1 long (1 s) |
| Overtemperature: a valid reading at the critical temperature (Settings maximum + 10 °C), also without a run, e.g. a stuck relay | 5 short |
| Sensor fault, e.g. the thermometer unplugged | 4 short |
| Link to the ESP32 lost during a run | 2 short, 1 long |
| Emergency shutdown: the run was stopped by the inactivity auto-off | 3 long (once) |

Each fault beeps once when it appears, does not repeat while it lasts and beeps
again only after 10 s without that fault, so a flickering contact or testing on the
bench stays quiet. The faults are counted separately: an unplugged thermometer does
not silence a lost link. Two faults at once play one after the other, the more
serious first. A lost link while idle (e.g. an ESP32 update) does not beep.

The Nano's RGB LED (red D13, green D9, blue D8) shows the machine state. The RGB
LED of the ESP32-C3 SuperMini Plus uses the same colours. The first matching row
applies, so a fault always shows and a run is not hidden by Wi-Fi trouble (after
15 s without Wi-Fi the ESP32 opens its setup network and, while nobody is connected to it, tries the saved network again every minute):

| State | Colour |
|---|---|
| Fault: sensor, no link between the boards; on the ESP32 also an overtemperature stop | red, blinking every 250 ms |
| Emergency shutdown by the auto-off (60 s) | white, blinking every 125 ms (on the plain SuperMini's single blue LED: blue, every 80 ms) |
| Run: overtime, the wafer is done | green, blinking every 500 ms |
| Run: baking (countdown) | yellow |
| Run: ready, setpoint reached | green |
| Run: heating up | red |
| No run, the ESP32 on its setup network | purple, blinking every 500 ms |
| No run, the ESP32 connecting to Wi-Fi | blue, blinking every 250 ms |
| No run | blue (dim on the ESP32) |

- The heater relay itself shows as the flame icon on the OLED.
- After power-on the Nano's LED blinks blue for up to 3 s while the OLED shows
  `Connecting...`; the ESP32's LED blinks red until the Nano answers (up to 1.5 s).
- "Ready" starts when the setpoint is first reached during a run and lasts until
  STOP. Raising the setpoint (web, encoder, Nano) during a run does not start the
  preheating again: the heater just heats to the new value, and the bake timer and
  wafer counting keep working. Preheating starts only with Start.
- Emergency shutdown (the inactivity auto-off stopped the run): the Nano plays
  three long beeps once, and its RGB LED and the ESP32 LED blink fast (white every
  125 ms; the plain SuperMini's blue LED blinks every 80 ms) for 60 s
  (`WAFFLE_AUTO_OFF_ALARM_MS`), or until a run starts or Start/Stop is pressed.
- Yellow is red plus dimmed green. If it looks orange or green, adjust
  `led_yellow_green` in `src/Arduino/config.h`.

The plain ESP32-C3 SuperMini has a blue LED instead, which shows Wi-Fi: steady
while connected, blinking every 250 ms while connecting and every 500 ms on the
setup network. See [Build and upload](#build-and-upload) for choosing the board.

### Bake timer

- The countdown starts when the lid is closed after having been open with a
  preheated plate (set temperature reached during the current run), i.e. after
  pouring. Reaching the setpoint with the lid closed does not start it. The Nano debounces the lid contact for 300 ms
  (`WAFFLE_LID_DEBOUNCE_MS`, so flicker counts as one opening) and then reports a lid change immediately, so the
  running countdown appears on the display within roughly one second.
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

The ESP32 serves it itself, with no cloud or internet access and no external
libraries. Dashboard, Settings, Wi-Fi setup and Login are views of one page,
`web/app.html`, stored gzipped in flash (about 19 KB). `tools/build_web.py` packs
it, the translations (`web/lang/*.json`, gzipped) and the icon (`web/favicon.svg`)
into `include/web_bundle.h`; PlatformIO runs the script before each ESP32
build. Edit the files in `web/`, never the generated header.

The browser keeps a copy of the page, the translations and the icon and asks
again each time with their ETag; until the firmware changes, the ESP32 answers
with a short `304 Not Modified`. The dashboard polls the status every second,
without the Settings values once the form is filled (`/api/status?live=1`), and
downloads the activity log again only when it has new entries.

The header has the logo (SVG, also the favicon), **Dashboard**, **Settings**,
the Nano link indicator, the **reset statistics** button (circular arrow, dashboard
only, two taps), the language and theme switches and, with login on, the
logout button.

### Dashboard

- Main card: arc thermometer (±5 °C band around the setpoint; thin marks at the
  minimum and maximum from Settings; red zone from the critical temperature, the
  maximum from Settings + 10 °C; the scale ends at `WAFFLE_MAX_TEMPERATURE_C` + 20,
  i.e. 0-220 °C now, and follows the compiled value, not Settings, so it never shifts), bake
  timer with lid state, temperature/time steppers, two preset buttons and
  **Save** (floppy-disk icon) and **Start/Stop**. A preset button (thermometer
  icon) puts the stored temperature into the setpoint; like the steppers, the change
  takes effect only after **Save**, so a stray tap changes nothing. By default
  134 °C for baking and 200 °C for burning in the plates.
- Six cards, in this order: wafers, estimate per hour, average bake, average
  lid-open time, temperature overshoot/undershoot within the chart range
  (computed in the browser, counted once the setpoint has been reached) and, last,
  energy consumption (estimate: heater-on time x configured heater power since
  the last statistics reset).
- Chart (15 min, 30 min, 1 h, 3 h): temperature and setpoint, lid, heating state.
- Baking statistics (shown on every screen width, also on phones): wafer-to-wafer cycle time (average/min/max; gaps over 5 minutes
  are breaks), share of ready time within ±5 °C, wafers per 10 minutes.
- System diagnostics and the activity log.
- **Lost connection:** after about 4 seconds without an answer all values show
  `N/A`, a red notice appears and the controls are disabled. If only the Nano is
  offline, the values coming from it show `N/A`.

### Settings

Network and identity, login (switch, admin user name and password), time (with the last synchronization), firmware upload (click or drop a `.bin`),
heating and protection, system actions. The time card shows the device time and the last successful NTP
synchronization. One **Save Settings** button; the device
restarts only if the network, login or password changed.

| Heating setting | Default | Range |
|---|---|---|
| Heater power | 800 W | 50-5000 W |
| Auto-off without lid movement | 30 min | 0-240 min, 0 = off |
| Temperature prediction | 64 s | 0-120 s, 0 = off (plain hysteresis) |
| Minimum temperature | 100 °C (`WAFFLE_MIN_TEMPERATURE_C`) | from 19 °C (`WAFFLE_MIN_TEMPERATURE_FLOOR_C`), below the maximum |
| Maximum temperature | 200 °C (`WAFFLE_MAX_TEMPERATURE_C`) | above the minimum, up to 200 °C: Settings can only lower it |
| Preset 1 | 134 °C (`WAFFLE_PRESET1_TEMPERATURE_C`) | between the minimum and maximum |
| Preset 2 | 200 °C (`WAFFLE_PRESET2_TEMPERATURE_C`), e.g. burning in the plates | between the minimum and maximum |
| Lid sensor inverted | off | on when the lid shows as open while it is closed |

The minimum and maximum bound the set temperature on the web, on the Nano's
encoder and in the Nano's own checks; a narrower range moves the set temperature
and the presets into it. They, the presets and the lid switch take effect at
once, without a restart. If a plate cannot get as hot as 200 °C, lower the
maximum (and with it preset 2) in Settings.

The ESP32 also stops the run 10 °C above the maximum from Settings (so at most at
`WAFFLE_MAX_TEMPERATURE_C` + 10 °C, 210 °C with the current `shared_config.h`).
Lowering the maximum while the plate is hotter than the new limit therefore stops
a running bake, and a run cannot start until the plate has cooled below it. Auto-off
and this limit are logged and are in addition to the Nano's own protections, not a
replacement.

Translations are in `web/lang/`, one JSON file per language with the same keys.
The default language is English; the choice is stored on the ESP32.

## Statistics and flash storage

The header button next to the language switch (dashboard only, two taps: **Really?**
appears for 4 s) zeroes the wafer counter (also on the OLED), averages, cycle times,
rate, energy and stability, and adds "Statistics reset" to the log. The temperature
graph, the heater bands and the log stay, and a running bake carries on. Use it after
a test bake, before the real work starts.

Statistics, history and log survive a restart or power loss:

- **Counters** (about 100 bytes) go to NVS 5 s after a wafer, a lid opening or a
  cycle was counted, and with every snapshot.
- **History and logs** (about 16 KB; a history sample is 10 bytes: median, min/max
  offset, standard deviation and reading count of the 10 s window) go to the `stats`
  partition: a ring of 6 slots of 5 sectors (20 KB each, 128 KB partition); each snapshot goes to the next slot, with a sequence number and CRC32,
  so an interrupted write leaves the previous snapshot valid. Written every 5 minutes
  while a run is on (or after new log entries), at most 60 s after a stop or a
  reset, and at once before a restart, settings change that restarts, or firmware
  update (web or ArduinoOTA). A snapshot with a different format is ignored.
- Wear: every sector is erased once per 6 snapshots; flash is rated for at least
  100 000 erases, so about 600 000 snapshots, or 5.7 years of a snapshot every 5
  minutes around the clock (about 17 years at 8 hours a day).
- After a power cut the graph shows a break where the device was off; the clock of
  the statistics continues, and is corrected once NTP is synced. A power cut loses
  at most the last 5 minutes of graph and log; the counters stay exact.
- Factory reset erases the saved data too.

## Data export

The download icon in the header of the temperature chart (dashboard) saves
`oblatkovac-YYYY-MM-DD_HH-MM.json` (`GET /api/export`, login required, streamed, no secrets: no Wi-Fi
or login passwords; pretty-printed: one key per line, log entries and sample rows one per line). It is meant for analysis, for example by an AI agent; give the agent
[docs/ANALYZE_EXPORT.md](docs/ANALYZE_EXPORT.md) with it, which explains the data, the pitfalls and a
step-by-step analysis (it also works as an agent skill). Structure:

- `meta`: format, firmware, export time, timezone, device name, `clockNowS` and
  `epochAtClock0` (Unix time = `epochAtClock0` + `sec`; `null` while the clock is not
  synced), units, plain-English `notes` and a description of every sample column.
- `settings`: target, duration, temperature range, presets, heater power, auto-off, lid
  direction, safe temperature.
- `stats`: counters, averages, cycle times, heater time, energy, stability, `per10`
  (`null` where a value is not available).
- `deviation`: computed on the device over samples with a run on, split by `ready` (the
  preheat is over): `running` and `ready` = the baking period, `preheat` = before the
  setpoint was first reached: `count`,
  `meanErrorC` (median temperature minus setpoint), `sdErrorC`, `maxOverC`, `maxUnderC`.
- `events`: `activities` (`sec`, `epoch`, `type`, `value`) and `heater`
  (`sec`, `state`, `baseline`).
- `samples`: `columns` and `rows`, one row per 10 s, at most 3 hours:
  `sec`, `epoch`, `temp` (median of the 1 s readings, °C), `min`, `max`, `sd`
  (standard deviation of those readings), `n` (readings in the window), `set`,
  `err` (`temp` − `set`), `heater` (indicator: 0 idle, 1 heating = preheat or relay on,
  2 holding = preheated, relay off), `lid` (0 closed, 1 open or opened within the 10 s),
  `run` (0/1), `ready` (1 = preheat over, the whole baking period, whatever the relay does). A row with `temp` `null` is a gap.

## Login and security

Login is **disabled by default**. While it is disabled, anyone on the network can
control the appliance **and upload firmware**.

When enabled, the single password (user name `admin` unless changed in Settings, password at least 8 characters) protects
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
reading `/api/language`, the favicon, `/login` and `/logout`. Changing the language
needs a login; signed out, the language button switches only the open page. While
the setup network is active, `/wifi`, the network scan, saving Wi-Fi credentials
and changing the language are open too, but only when login is off or no Wi-Fi is saved yet;
with login on and a saved network they need the login.

## Wi-Fi setup and device name

If no Wi-Fi is saved, or the saved network cannot be joined within 15 seconds
(also after a connection is lost), the ESP32 starts the setup network
`Oblatkovac-Setup-XXXX`. It is an **open** network with a captive portal at
`192.168.4.1`. The `/wifi` page scans for networks, saves the credentials and
restarts the device. With a saved network the ESP32 retries it every minute while nobody is
connected to the setup network, and closes the setup network once it is back on the home Wi-Fi.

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
- **Hold for 10 s** (keep holding past the IP screen) resets the statistics and
  counters like the dashboard button: three short beeps, the `#N` counter goes to 0,
  graph and log stay. The IP screen stays up while you keep holding; from 8 s the display reads `Reset counters / keep holding...`, at 10 s three beeps sound and `Counters reset OK` shows for 2 s. Without a link to the ESP32 one long beep sounds and nothing
  is reset. Releasing earlier does nothing.

## Build and upload

Run PlatformIO from this folder. Replace `COMx` with the port of the board.

```
pio run -e esp32c3 -t upload --upload-port COMx
pio run -e esp32c3_plus -t upload --upload-port COMx
pio run -e nano -t upload --upload-port COMx
pio run -e nano_oldbootloader -t upload --upload-port COMx
```

Pick the ESP32 environment for the board you have:

| Board | Environment | Board LED |
|---|---|---|
| ESP32-C3 SuperMini (black, chip antenna) | `esp32c3`, over the air `esp32c3_ota` | blue LED, Wi-Fi state |
| ESP32-C3 SuperMini Plus (red, U.FL connector) | `esp32c3_plus`, over the air `esp32c3_plus_ota` | RGB LED, machine state |

The rest of the firmware is the same. A build for the other board runs too; only
its LED is wrong. On the Plus a blue LED shares GPIO8 with the RGB LED and stays
off.

The ESP32 firmware is split into modules in `src/ESP32/` (overview at the top of
`main.cpp`); the Nano firmware is `src/Arduino/main.cpp`.

Use `nano_oldbootloader` for Nano clones with the old 57600-baud bootloader.
`pio run` builds the default targets (`esp32c3` and `nano`) without uploading;
`pio run -e esp32c3_plus` builds the SuperMini Plus firmware.
Flash both boards when the UART protocol changes. Nano memory is limited: check
the flash usage printed by the build.

USB uploads to the ESP32-C3 use the native USB reset sequence before flashing and
a watchdog reset afterwards (esptool 4.9.0 is pinned for this).

**Over the air** (ESP32 only), either:

- upload `.pio/build/esp32c3/firmware.bin` (SuperMini) or
  `.pio/build/esp32c3_plus/firmware.bin` (SuperMini Plus) on the Settings page, or
- set the environment variables `ESP32_OTA_HOST` and `ESP32_OTA_PASSWORD` and run
  `pio run -e esp32c3_ota -t upload` (or `-e esp32c3_plus_ota`).

ArduinoOTA runs only while the ESP32 is connected to a Wi-Fi network. The
partition table has two OTA application slots and a 128 KB `stats` partition for
the saved statistics (see *Statistics and flash storage*). A web or OTA update
does not rewrite the partition table, so a device flashed before the `stats`
partition existed must be flashed **once over USB** (`pio run -e esp32c3 -t upload`)
to get it; until then only the counters are saved.

Bench-check the UART link, thermostat and STOP behavior with the heater load
disconnected before using the appliance. Flash the Nano first on a new
installation so the ESP32 can import its EEPROM settings.

## Configuration and stored data

`include/shared_config.h` is shared by both firmware targets:

| Setting | Value |
|---|---|
| `WAFFLE_DEFAULT_TEMPERATURE_C` | 134 °C, the set temperature on a fresh device |
| `WAFFLE_MIN_TEMPERATURE_C` | 100 °C, default minimum (adjustable in Settings) |
| `WAFFLE_MAX_TEMPERATURE_C` | 200 °C, default maximum and its ceiling: Settings can only lower it |
| `WAFFLE_PRESET1_TEMPERATURE_C`, `WAFFLE_PRESET2_TEMPERATURE_C` | 134 °C (the default temperature) and 200 °C, defaults of the two preset buttons |
| `WAFFLE_MIN_TEMPERATURE_FLOOR_C` | 19 °C, the lowest minimum Settings accept |
| Bake time default / range | 30 s, 10–90 s |
| `WAFFLE_DEFAULT_PREDICT_S`, `WAFFLE_MAX_PREDICT_S` | 64 s / 120 s, default and ceiling of the temperature prediction |
| `WAFFLE_ENCODER_EDIT_TIMEOUT_MS` | 10 000 ms |
| `WAFFLE_BUZZER_BEEP_MS` | 1 000 ms, the long beep (end of the bake, lost link) |
| `WAFFLE_BUZZER_SHORT_MS`, `WAFFLE_BUZZER_GAP_MS` | 150 ms / 150 ms, short beeps and the pause between them |
| `WAFFLE_BUZZER_ALARM_REARM_MS` | 10 000 ms without a fault before the fault beeps can sound again |
| `WAFFLE_DEBUG` | 0 (see logging) |
| `WAFFLE_DEBUG_TIMING` | 0 (see logging) |
| `WAFFLE_NANO_LOG` | 0 (Nano status messages on USB; see logging) |
| `WAFFLE_WIFI_LED_ACTIVE_HIGH` | 0 (LOW switches the blue Wi-Fi LED on GPIO8 on, as on the ESP32-C3 SuperMini; environment `esp32c3` only). Set to 1 for an active-high LED |
| `WAFFLE_RGB_LED_BRIGHTNESS` | 10 (percent; the RGB LED of the SuperMini Plus, environment `esp32c3_plus`) |
| `WAFFLE_BOARD_SUPERMINI_PLUS` | set by the PlatformIO environment, do not edit |

- ESP32 NVS stores Wi-Fi credentials, set temperature and time, language, network
  and time settings, the login switch and the password, heater power, auto-off time,
  temperature prediction,
  the temperature range, the two presets, the lid sensor switch and the admin user name.
- A build checks that the temperature values in `shared_config.h` fit together
  (floor ≤ minimum < maximum ≤ 240 °C, default temperature inside the range,
  presets between the floor and the maximum).
- On first start without saved settings, the ESP32 imports temperature and time
  from the Nano's EEPROM; afterwards the ESP32 is authoritative.
- Saved in flash (see *Statistics and flash storage*): the completed-bake counter
  and the other statistics (average bake duration including overtime, average
  lid-open time, wafers per hour from the last 10 intervals between bakes,
  heater-on time, cycle times, temperature stability) in NVS, and 3 hours of
  temperature history (one sample every 10 s), heater events and the activity log
  in the `stats` partition. Only login sessions are lost on restart.

## HTTP API

POST bodies are `application/x-www-form-urlencoded`, except the firmware upload.
"Login" means a session or Basic authentication is needed when login is enabled.

| Method and path | Purpose | Access |
|---|---|---|
| `GET /`, `/settings` | Web interface | login |
| `GET /wifi` | Wi-Fi setup page | login; open in setup mode |
| `POST /savewifi` (`ssid`, `pass`) | Save Wi-Fi and restart | login; open in setup mode |
| `GET /api/wifi-scan` (`start=1`) | Scan for networks | login; open in setup mode |
| `GET /api/status` (`live=1`: without the Settings values), `/api/history` (`from`), `/api/events` | Dashboard data | login |
| `GET /api/export` | Download everything stored as one JSON file (see *Data export*) | login |
| `POST /api/control` (`cmd=RUN` or `STOP`) | Start or stop; GET returns 405 | login |
| `POST /api/settings` (`target`, `duration`) | Bake settings | login |
| `POST /api/save-settings` | All Settings page values | login |
| `POST /api/time-sync` | Synchronize time now | login |
| `POST /api/reset-stats` | Zero the statistics and counters; graph, heater bands and log stay | login |
| `POST /api/reconfigure-wifi`, `/api/restart`, `/api/wifi/forget`, `/api/factory-reset` | System actions | login |
| `POST /update` (multipart field `firmware`) | Firmware upload; `GET` redirects to Settings | login |
| `GET /login`, `POST /login` (`username`, `password`), `GET /logout` | Sessions | public |
| `GET /api/version` | Version, build time, login on, setup mode; network name only in setup mode or when signed in | public |
| `GET`/`POST /api/language` (`language=sk` or `en`) | UI language | public |
| `GET /api/translations?lang=sk` | UI strings | public |
| `GET /metrics` | Prometheus text format 0.0.4, no credentials | public |
| `GET /favicon.svg`, `/favicon.ico` | Icon | public |

Status, history, events and metrics are sent in chunks from a small buffer, so a
long answer never needs one large block of RAM. `minTemp` and `maxTemp` in
`/api/status` are the range from Settings, `minTempFloor` and `maxTempLimit` its
compiled bounds, `preset1` and `preset2` the preset temperatures. Besides the dashboard values,
`/api/status` reports `evRev` (grows with every new activity or heater event),
`maxLoopMs` (the longest main-loop pass since boot) and `slowLoops` (passes of
1 s or more). `/metrics` has the last two as `esp32_loop_max_ms` and
`esp32_loop_slow_total`.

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
CMD,seq,SET,target,duration,minTemp,maxTemp
CMD,seq,STATE,target,duration,run,count,remaining,overtime,mode,ip,minTemp,maxTemp,autoOff,predictS
```

- `mode`: 0 idle, 1 countdown, 2 overtime.
- `ip`: eight hex digits, first octet first (`C0A80164` = 192.168.1.100),
  prefixed with `P` for the setup network, or `0` when there is no address.
- `minTemp`, `maxTemp`: the range of the set temperature from Settings. The Nano
  uses it for its checks and the encoder, and rejects a command whose range lies
  outside `WAFFLE_MIN_TEMPERATURE_FLOOR_C`..`WAFFLE_MAX_TEMPERATURE_C`. Until the
  first command it uses `WAFFLE_MIN_TEMPERATURE_C`..`WAFFLE_MAX_TEMPERATURE_C`.
  All fields are required, so flash both boards together.
- `autoOff`: 1 while the ESP32 signals an auto-off shutdown (60 s), else 0; the
  Nano beeps on the change to 1. Optional: a Nano without it ignores it, an ESP32
  without it never triggers the beep.
- `predictS`: the thermostat's temperature prediction from Settings, 0–120 s.
  Optional: without it the Nano uses `WAFFLE_DEFAULT_PREDICT_S`. It is not stored
  on the Nano, which cannot heat without `STATE` messages anyway.

`STATE` is sent every 500 ms, and earlier (at least 200 ms after the previous
message) when the lid moves or the countdown value changes. After boot or a lost
link the ESP32 starts with `HELLO`.

Nano → ESP32:

```
ACK,seq,OK|ERR
IO,seq,temperature,lidClosed,heater,sensorFault,editMode,lidOpenSeconds,link,target,duration
EV,seq,START
EV,seq,STOP
EV,seq,RESETSTATS
EV,seq,SET,target,duration
```

- `temperature` has one decimal; `-1.0` means no valid reading.
- `lidClosed`: the lid contact as wired (HIGH on pin 6 = 1). The ESP32 turns it
  round when "Lid sensor inverted" is on in Settings.
- `editMode`: 0 not editing, 1 temperature, 2 time.

The Nano answers every command with `ACK`, pending events and `IO`. It also sends
`IO` on its own when the lid changes, unless a command is arriving at that moment
(SoftwareSerial cannot receive while sending).

## Logging and troubleshooting

The ESP32 logs to USB serial at 115200 baud: boot, Wi-Fi, link, relay, user
actions and errors. The Nano's status messages are off by default (see
`WAFFLE_NANO_LOG` below). The ESP32-C3 uses native USB, so messages printed before the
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

`WAFFLE_NANO_LOG 1` adds the Nano's status messages on its USB port. It is 0 by
default, which saves about 3 KB of the Nano's flash and 280 bytes of RAM.

| Symptom | Check |
|---|---|
| `ESP32 OFFLINE` on the OLED or Nano shown offline on the web | Wiring and level shifter, common ground, both boards flashed |
| `TEMP SENSOR DISCONNECTED` | Thermistor and its connector |
| Countdown does not start | The set temperature must be reached and the lid closed during a run |
| The lid shows as open while it is closed | Settings: switch on "Lid sensor inverted" |
| Web page not found by name | Hold the encoder button for 3 s to read the IP address |
| A run stops by itself and the Nano shows offline for a moment | `maxLoopMs` and `slowLoops` in `/api/status`: after 2 s without a message the Nano drops the link, so a main-loop pass close to that means the ESP32 was busy too long |
| Forgotten password | Erasing the ESP32 flash removes all stored settings (`pio run -e esp32c3 -t erase`), then upload again |

## License

See [`LICENSE`](../LICENSE) in the repository root.
