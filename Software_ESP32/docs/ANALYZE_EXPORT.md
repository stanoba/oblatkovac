---
name: oblatkovac-data-analysis
description: Read and analyse a JSON export (oblatkovac-YYYY-MM-DD_HH-MM.json) from the Oblatkovac wafer maker controller; temperature regulation quality, deviation from the setpoint, wafer cycles, lid openings, sensor noise.
---

# Analysing an Oblatkovac export

Use this when you are given `oblatkovac-YYYY-MM-DD_HH-MM.json` (download icon above the chart on the controller's dashboard, `GET /api/export`) and asked what the data says.

## What the device is

An electric wafer maker. An ESP32 runs the web UI, statistics and bake logic; an Arduino Nano runs the thermostat (relay with a 0.5 °C hysteresis on the temperature predicted `settings.predictS` seconds ahead from its trend; with 0, and in older firmware without that setting, on the measured temperature), lid contact, buttons and display. A run is started with Start; the plates preheat to the setpoint ("ready"); the user opens the lid, pours batter, closes it; a countdown (bake time) runs; when it ends the lid is opened and the wafer counts as done.

## Source code and context

Repository: <https://github.com/stanoba/oblatkovac> (branch `dev` has the newest firmware). Read the code when a number needs explaining; the firmware is in `Software_ESP32/`:

| File | What it explains |
|---|---|
| `README.md` | behaviour, safety rules, LED/buzzer signals, HTTP API, UART protocol, data export and flash storage |
| `src/ESP32/stats.cpp`, `stats.h` | how samples (median, min, max, sd of 1 s readings), the activity log and the statistics are built |
| `src/ESP32/bake.cpp` | run states, preheat ("ready"), countdown/overtime, when a wafer counts, auto-off and overtemperature stop |
| `src/ESP32/nano_link.cpp` | events from the Nano (lid, heater, Start/Stop), what is logged and when |
| `src/ESP32/web_json.cpp` | the export itself (`writeExport`) and the other JSON bodies |
| `src/ESP32/persist.cpp` | what survives a restart (counters in NVS, history and logs in the `stats` partition) |
| `src/Arduino/main.cpp` | the Nano: thermistor reading, predictive relay thermostat, lid debounce, display and buzzer |
| `include/shared_config.h` | temperature range, bake time limits, debounce and alarm constants |

## File structure

| Key | Content |
|---|---|
| `meta` | format, firmware, export time, `clockNowS` (statistics clock now, continues across restarts), `realUptimeS` (seconds since the last physical start of the ESP32, i.e. how long the current session has run), `epochAtClock0`, `sampleIntervalS` (10), `limits` (buffer sizes: samples 1080, activities 100, heater events 200; a list that long has lost its oldest entries), `units`, `columns` (one-line description of every sample column), `notes` |
| `settings` | `target`, `duration` (bake time s), `minTemp`/`maxTemp`, presets, `coilW` (heater W), `autoOffMin`, `safeTemp`, `predictS` (temperature prediction in s, 0 = off; it is the value at export time) |
| `stats` | counters since the **last statistics reset**: `completed`, `openingEvents`, `bakeAvgS`, `lidOpenAvgS`, `ratePerHour`, `cycleAvgS/MinS/MaxS`, `heaterOnS`, `readyS`, `energyWh`, `stabilityPct` (share of the time in state "ready" that the temperature was within 5 °C of the setpoint), `per10` (wafers completed in each of the last six 10-minute windows, oldest first) |
| `deviation` | device-side summary of `err` for `running` and `ready` (run = 1 and ready = 1, the baking period) and `preheat` (run = 1, ready = 0): `count`, `meanErrorC`, `sdErrorC`, `maxOverC`, `maxUnderC` |
| `events.activities` | log: `{sec, epoch, type, value}` in time order |
| `events.heater` | heater state changes `{sec, state, baseline}` |
| `samples` | `{columns:[…], rows:[[…]]}`, one row per 10 s, newest last, at most 1080 rows (3 h) |

Sample columns: `sec, epoch, temp, min, max, sd, n, set, err, heater, lid, run, ready` (`ready` exists from export format version 2; in version 1 files use `heater == 2` as an approximation, which misses the moments the relay is on). The same approximation applies in a version 2 file to history recorded by older firmware and restored after the update.

- `sec`: seconds on the device's statistics clock. It continues across restarts. `Unix time = meta.epochAtClock0 + sec` (null when the clock was never synced). `epoch` is that value per row.
- `temp`: **median** of the 1 s readings in the 10 s window (°C). `min`, `max`: extremes of those readings. `sd`: population standard deviation of them. `n`: how many readings (normally 10).
- `set`: setpoint. `err = temp - set` (positive = hotter than the setpoint).
- `heater`: the indicator colour. 0 idle (stopped), 1 heating (preheat, or the relay is on), 2 holding (preheated, relay off). During baking it flips between 1 and 2 with the relay, so it is **not** a preheat flag.
- `ready`: 1 while a run is on and its preheat is over (setpoint reached), for the whole baking period; 0 in the preheat and when stopped.
- `lid`: 0 closed, 1 open **or opened at any point in the window**.
- `run`: 1 while a run is on.
- `temp = null`: a gap (sensor fault, or the device was off between two snapshots); heater, lid, run, ready are 0 there.

Activity types you will meet: `run_started`, `run_stopped`, `heater_on`, `heater_off`, `temp_reached`, `lid_open`, `lid_closed` (value = seconds the lid was open, whole seconds, so 0 means under 1 s), `timer_done` (the countdown reached the set bake time; value = that time) and `bake_complete` (the wafer counts only when the lid is opened after the timer elapsed; value = seconds from countdown start to opening, including overtime). A `timer_done` without a following `bake_complete` means the run was stopped, the device restarted or the plate lost power before the lid was opened, so no wafer was counted, `target_changed`, `time_changed` (the bake time setting was changed; value = new seconds, not the clock), `stats_reset`, `auto_off`, `overtemp_stop`, `device_restart` (restart requested from the web), `device_boot` (written at every start; value = ESP32 reset reason: 1 power-on, 2 external, 3 software, 4 panic, 5 interrupt watchdog, 6 task watchdog, 7 watchdog, 9 brownout).

## Choosing the temperature prediction (`predictS`)

The right value depends on how far the sensor lags behind the heater, so measure it on each machine.

1. In Settings set *Temperature prediction* to **0** and save.
2. Start from a plate well below the set temperature (ideally cold). Keep the lid closed and do not bake.
3. Leave the run on until the temperature has peaked above the set temperature and clearly falls again (a few minutes after "ready"), then download the export.
4. From the rows of that run take:
   - `rate`: how fast `temp` rose in the last minute before it first reached `set`, in °C/s,
   - `overshoot`: the highest `temp` afterwards minus `set`, in °C.
5. Start with `predictS` ≈ `overshoot / rate`, at most 120. Example: 10.7 °C / 0.157 °C/s ≈ 68 s, so 64. For a small overshoot (a sensor on the plate) this estimate comes out high: start about 10 s lower, down to 0.
6. Set the value, bake as usual and export again. Compare the baking rows (`run == 1`, after the set temperature was first reached):
   - still overshooting after the preheat: raise it,
   - the average sits clearly below `set` while baking, or "ready" takes too long: lower it.

## Pitfalls

1. **Counters, events and samples can cover different periods.** Counters and `stats` survive restarts and are zeroed only by a statistics reset; the graph and events are limited to 3 h / 100 log entries, and a firmware update that changes the format can drop them. Do not divide `stats` by the sample period.
2. `deviation.running` and `deviation.ready` exclude the preheat phase (version 2; it is in `deviation.preheat`). In older files `running` includes the preheat with large negative errors: filter yourself (`run == 1 and ready == 1`).
3. A power cut shows as a `temp = null` row; do not interpolate across it.
4. `lid` is a 10 s resolution flag. For exact lid timing use the `lid_open` / `lid_closed` events, which have second resolution. Bursts of several events in one second are contact flicker on firmware older than the 300 ms lid debounce.
5. `sd`, `min`, `max` describe noise **within** a window. Large spread with a normal median means a few bad readings (electrical interference, often from a USB-powered Nano, relay switching or the lid/sensor cable), not a real temperature swing.
6. Plate temperature is what the thermistor reads; it is not the batter temperature or the wafer quality.
7. `epoch` from an unsynced clock is null; fall back to `sec`.
8. `events.heater` entries with `baseline: true` are the first state reported after the device started, not a relay switch.
9. Log entries can come from before a firmware update or from an earlier configuration (the log survives restarts). A `device_boot` event marks every start, and `value` tells power-cut (1, 9) from software restart (3) or crash (4 to 7). Do not blame today's firmware for entries before the last `device_boot` without checking `meta.firmware` and the date.
10. After a restart, once the clock is synced the statistics clock is moved forward by the time the device was really off, so `epochAtClock0` and the `sec` of entries recorded after the restart change; older entries keep their `sec`. Compare entries by `epoch` when it is present. Files from firmware before this fix can have many early rows with `sec = 0` and one identical `epoch`: their time is unknown, ignore it.
11. The activity log holds only the last 100 entries; if `len(activities) == meta.limits.activities`, the start of the session is missing.

## How to analyse

1. **Validate**: row count, `epoch` monotonic, gaps (`temp` null), windows with `n < 10`, whether `meta.exportedAt…` and the last `sec` agree, whether a `stats_reset` event splits the data.
2. **Phases**: from `events.heater` and `events.activities`: preheat (`run_started` → `temp_reached`), holding at setpoint, baking cycles (`lid_closed` → `timer_done` → `bake_complete`), stop.
3. **Regulation quality** (rows with `run == 1`, `ready == 1`, `temp` not null): mean and SD of `err`, max over/under, share of time within ±2 °C, how fast the plate recovers to the setpoint after a lid opening (rows after each `lid_open`).
4. **Wafer cycles**: differences of consecutive `bake_complete` `sec` (the device ignores gaps over 300 s as breaks), bake duration vs. `settings.duration`, trend over the session, wafers per hour.
5. **Lid openings**: count `lid_open` events, durations from `lid_closed.value`, temperature drop after an opening (`temp` in the next 20 s vs. the row before).
6. **Heater**: relay duty (share of `ready == 1` rows with `heater == 1`, a 10 s snapshot), cycle period from `events.heater` timestamps, energy `heaterOnS × coilW / 3600`.
7. **Measurement quality**: median and worst `max - min` per window, share of windows over 5 °C; see pitfall 5.

Report: what the data covers (period, number of wafers, setpoint), the key numbers, anything unusual, and the limits above. State clearly when a conclusion rests on few rows.

## Starting code (pandas)

```python
import json, sys
import pandas as pd

d = json.load(open(sys.argv[1]))
rows = d["samples"]
df = pd.DataFrame(rows["rows"], columns=rows["columns"])
ev = pd.DataFrame(d["events"]["activities"])
heat = pd.DataFrame(d["events"]["heater"])

print("rows", len(df), "gaps", int(df["temp"].isna().sum()), "windows with n<10:", int((df["n"] < 10).sum()))
lim = d["meta"].get("limits", {})
if len(ev) >= lim.get("activities", 100):
    print("WARNING: the activity log is full, the start of the session is missing")
boots = ev[ev["type"] == "device_boot"]
print("device starts in the log:", [(int(r.sec), int(r.value)) for r in boots.itertuples()])

ready = df[(df["run"] == 1) & (df["ready"] == 1) & df["temp"].notna()]
print("ready: n=%d mean err=%.2f sd=%.2f max over=%.2f max under=%.2f" % (
    len(ready), ready["err"].mean(), ready["err"].std(ddof=0), ready["err"].max(), ready["err"].min()))

df["spread"] = df["max"] - df["min"]
print("window spread: median %.1f C, worst %.1f C, windows over 5 C: %d" % (
    df["spread"].median(), df["spread"].max(), int((df["spread"] > 5).sum())))

done = ev[ev["type"] == "bake_complete"]
cycles = done["sec"].diff().dropna()
cycles = cycles[cycles <= 300]  # the device treats a longer gap between wafers as a break, not a cycle
print("wafers", len(done))
if len(cycles):
    print("cycle s: mean %.1f min %d max %d" % (cycles.mean(), cycles.min(), cycles.max()))

for s in ev.loc[ev["type"] == "lid_open", "sec"].head(5):
    near = df[(df["sec"] >= s) & (df["sec"] <= s + 20)]
    print("lid_open at", s, "-> temp range", near["temp"].min(), near["temp"].max())
```

Run it as `python script.py oblatkovac-YYYY-MM-DD_HH-MM.json`.
