# BoothCounter

A low-cost foot-traffic estimator for craft-show and market booths, built on an **ESP32-C3**.

It passively listens for Bluetooth Low Energy (BLE) advertisements and logs, once a minute, how many unique devices it heard — all of them, and "near" ones with a signal stronger than a set threshold. Each minute is saved to flash, so unplugging it loses at most the minute in progress. You check the numbers from your phone; no internet, app or account needed.

## Important: it counts devices, not people

Treat the output as a **traffic index**, not a headcount:

- Phones rotate their Bluetooth address every few minutes, so one person can look like several devices over time (counting per minute limits this).
- Some phones are quiet in a pocket; kids often carry none; some people carry a phone, watch and earbuds.
- Signals travel through booth walls, so neighbouring vendors and the next aisle are heard too (the "near" threshold limits this).
- Your own phone, card reader and earbuds are always there — the per-show **Min** column shows that background level.

**Calibrate it:** at one show, hand-count people for ~10 minutes and compare to the "near" count for the same minutes. That gives you a ratio to apply to later shows. Expect it to shift somewhat between venues.

## Hardware

- Any ESP32-C3 board with native USB (e.g. ESP32-C3 SuperMini or DevKitM-1). No sensors or wiring.
- A USB phone charger or power bank to run it at a show.

## Build and flash

Requires [PlatformIO](https://platformio.org/).

```bash
pio run -t upload
```

Watch the serial log:

```bash
pio device monitor
```

> **Windows:** if the build fails with `opening dependency file ... No such file or directory`, the project path is too long. Move the project to a shorter path, or add a short `build_dir` under a `[platformio]` section in `platformio.ini`.

## Using it at a show

1. Power it up. Counting starts automatically.
2. On your phone, join Wi-Fi **BoothCounter** (default password `craftshow`) and open **http://192.168.4.1**.
3. Open the page at least once per show day — the board has no clock and takes the time from your phone. Earlier minutes from that power-up get correct timestamps too.

The page shows:

- nearby devices in the last minute, session average and peak
- a bar chart of the last 60 minutes
- a summary table per power-up (start time, hours, avg / peak / min nearby)
- the "near" signal threshold (adjustable): about `-60` dBm = at your table, `-70` = booth plus the aisle in front, `-80` = much of the room
- **Download CSV** and **Erase all data**

**Change the Wi-Fi password** in `src/main.cpp` (`AP_PASS`, 8+ characters) before using it at a real show — otherwise anyone nearby who reads this README could join and erase your data.

## CSV format

```
boot,minute,local_time,devices_all,devices_near
3,1,2026-11-21 09:01,14,5
```

- `boot` — power-up number (one per show / power cycle)
- `minute` — minutes since that power-up
- `local_time` — filled in once a phone has opened the page during that power-up
- `devices_all` / `devices_near` — unique devices heard that minute

Storage: about 30 bytes per minute; the ~900 KB data area holds months of shows.

## Serial commands (115200 baud)

| Key | Action |
|---|---|
| `s` | status |
| `d` | dump the raw log |
| `a` | dump time anchors |
| `n` | list devices heard so far this minute, with signal strength |
| `X` | erase all data |

## Settings

At the top of `src/main.cpp`:

| Setting | Default | Meaning |
|---|---|---|
| `AP_SSID` | `BoothCounter` | Wi-Fi network name |
| `AP_PASS` | `craftshow` | Wi-Fi password (8+ chars) |
| `DEFAULT_NEAR_RSSI` | `-70` | "near" threshold in dBm (also settable from the page) |
| `SCAN_SECONDS` | `10` | length of each BLE scan |
| `MAX_PER_MIN` | `400` | max unique devices tracked per minute |
