# BoothCounter

A low-cost foot-traffic estimator for craft-show and market booths, built on an **ESP32-C3**.

It passively listens for Bluetooth Low Energy (BLE) advertisements and logs, once a minute, how many devices are around your booth, how many people **stopped** rather than walked past, and the **total of unique devices** for the whole show. Each minute is saved to flash, so unplugging it loses at most the minute in progress. You check it from your phone; no internet, app or account needed. A report script then combines the counts with your Square or PayPal sales.

## Important: it counts devices, not people

Treat the output as a **traffic index**, not a headcount:

- Phones rotate their Bluetooth address every few minutes, so one person can look like several devices over time (counting per minute limits this; the whole-show unique total is affected most, so it reads high).
- Some phones are quiet in a pocket; kids often carry none; some people carry a phone, watch and earbuds ("phones & watches only" mode limits this).
- Signals travel through booth walls, so neighbouring vendors and the next aisle are heard too (the "near" threshold limits this).
- Your own phone, card reader and neighbours' gear are always there (devices nearby for 20+ minutes are ignored automatically).

**Calibrate it:** at one show, hand-count people who stop at your booth for ~30 minutes and compare to the counter's "stopped" number for the same time. Hand count ÷ counter stops is your ratio — pass it to the report script as `--people-per-stop`. Expect it to shift somewhat between venues.

## What it measures

Every minute, for each device heard:

| Term | Meaning |
|---|---|
| **near** | signal stronger than the threshold (default -70 dBm ≈ your booth + the aisle in front) |
| **phones & watches** | the device identifies itself as one: iPhone / Apple Watch / iPad, Samsung Galaxy, Garmin, Google Nearby, or a phone/watch "appearance" tag. AirPods, AirTags, beacons, TVs, laptops and speakers are left out. Many Android phones don't identify themselves, so this mode undercounts Android users — switch to "All Bluetooth devices" if your crowd is mostly Android. |
| **stop** | near for 30+ seconds (change it on the page). Timed in 5-second steps, and going unheard for up to 20 seconds doesn't break a stay. Counted once per visit; a device gone for more than 3 minutes and back is a new visit. Shorter settings start to count slow walkers. |
| **unique** | different devices that came near during the whole show. Each counts once, even if it leaves and comes back, until its Bluetooth address changes. |
| **stationary** | heard for 20+ minutes in a row — your card reader, your own phone, a neighbour's speaker. Ignored in every count from then on. (Their first 19 minutes are counted, and your own phone usually adds one "stop" per power-up.) |

## Hardware

- Any ESP32-C3 board with native USB (e.g. ESP32-C3 SuperMini or DevKitM-1). No sensors or wiring.
- A USB phone charger or power bank to run it at a show. Some power banks switch off when the draw is small (the counter uses roughly 80–100 mA) — test yours for a few hours first.

### Status LED

| LED | Meaning |
|---|---|
| on for 1.5 s at power-up | starting |
| 1 short blip every 5 s | running |
| 2 blips | a minute was saved |
| fast blipping | storage problem |

Set for the **ESP32-C3 SuperMini** (blue LED on GPIO 8). For a **DevKitM-1** set `LED_IS_RGB = true`; to turn it off set `LED_PIN = -1` (top of `src/main.cpp`).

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
2. On your phone, join Wi-Fi **BoothCounter** (default password `craftshow`). The counter page should open by itself; if not, go to **http://192.168.4.1**. (If the pop-up window is cramped, or **Download CSV** doesn't work in it, open the address in your normal browser while still on the BoothCounter Wi-Fi.)
3. **Type the show name** and tap Save.
4. Open the page at least once per show day — the board has no clock and takes the time from your phone. Earlier minutes from that power-up get correct timestamps too.

The page shows:

- **unique phones & watches (or all devices) this show**
- how many were nearby in the last minute, devices heard, stationary devices ignored
- people who **stopped at the booth**, average and peak nearby
- a bar chart of the last 60 minutes
- **your shows, ranked** (see below)
- settings: phones & watches only vs all devices, and the "near" threshold — about `-60` dBm = at your table, `-70` = booth plus aisle, `-80` = much of the room; and how many seconds of staying nearby count as a stop
- **Download CSV** and **Erase all data**

### Comparing shows

Under **Compare your shows**, every show on the counter is listed best first. Choose what to rank by:

- **Stops per hour** and **devices per hour**: fair between short and long shows. Each show also lists its busiest hour (the clock hour with the most stops).
- **Left after booth fee** and **sales per stop**: open **Sales, fee and note** under a show and type in your total sales and the booth fee. "Left after fee" is sales minus the fee only; it doesn't include what your goods cost.

The note is for anything that explains an odd day, such as weather, your booth spot or a nearby event.

Shows under 30 minutes are listed but not ranked. For a fair comparison, use the same settings and put the counter in a similar spot each time. Shows logged by older firmware counted a stop after 2 minutes instead of 30 seconds, so their stops read lower.

Sales, fees and notes stay on the counter. **Download show table** saves one row per show for a spreadsheet, using the "Count" setting chosen on the page. **Erase all data** removes them too.

### If the power is cut

Everything logged so far is kept; you lose at most the minute in progress. Open the page again after the power returns. If the counter was off for less than 4 hours, it carries on the same show: the name, totals and unique count continue, and devices already counted are not counted again. After a longer gap it starts a new show. If it carried on but you have moved to a different show, tap **This is a different show**.

This needs the page to have been opened at least once before the power cut, because that is how the counter knows the time.

To avoid counting a device twice, the counter stores a scrambled ID for each one, never the Bluetooth address itself.

### Wi-Fi password

**Change it before a real show**: anyone nearby who reads this README could otherwise join and erase your data. Type a new one (8 to 63 characters) under **Wi-Fi password** on the page and tap **Change**. Every phone then has to join again with the new password; yours may need to forget the BoothCounter network first. The new password stays after a power cut, a firmware update or **Erase all data**.

**Forgot it?** Connect the board to a computer by USB, open the serial monitor and type a capital `P`. The password goes back to `craftshow` and your counts are kept.

## Show report

`tools/show_report.py` (Python 3, no installs) turns your downloaded CSVs into a per-show report: visitors, busiest hour, sales, revenue, conversion and revenue per visitor.

```bash
python tools/show_report.py booth-counts.csv --sales transactions.csv --people-per-stop 1.3 --out report.md
```

- `--sales` takes one or more Square or PayPal exports, or any CSV with `date`, `time` and `amount` columns. Refunds and non-completed payments are skipped; item-level exports are combined per transaction.
- Sales are matched to shows by time, so both files need to be in the same time zone, and the counter needs its time set (open the phone page once per day).
- Power-ups with the same show name on the same day (e.g. after a power cut) are merged.
- `--mode all` reports all Bluetooth devices instead of phones & watches.
- Use `--amount-col "Column Name"` if the amount column isn't found.

## CSV format

```
boot,minute,local_time,show,devices_all,devices_near,phones_near,stops_all,stops_phones,stationary,new_near,new_phones
3,1,2026-11-21 09:01,Holiday Fair,14,5,3,1,1,2,4,2
```

| Column | Meaning |
|---|---|
| `boot` | power-up number |
| `minute` | minutes since that power-up |
| `local_time` | filled in once a phone has opened the page during that power-up |
| `show` | show name entered on the page |
| `devices_all` | unique devices heard that minute (stationary excluded) |
| `devices_near` | of those, near |
| `phones_near` | of those, phones & watches |
| `stops_all` / `stops_phones` | new stops that minute (all devices / phones & watches) |
| `stationary` | stationary devices ignored that minute |
| `new_near` / `new_phones` | devices / phones & watches near for the first time this show; add them up for the unique total. Blank for rows logged by older firmware |

Storage: about 40 bytes per minute; the ~900 KB data area holds months of shows. Rows logged by earlier firmware versions still load (the new columns read as 0).

## Serial commands (115200 baud)

| Key | Action |
|---|---|
| `s` | status |
| `d` | dump the raw log |
| `a` | dump time anchors, show names and which power-ups belong to the same show |
| `n` | list devices heard so far this minute: signal, near, phone/watch, stationary |
| `P` | put the Wi-Fi password back to the starting one (keeps all data) |
| `X` | erase all data |

## Settings

At the top of `src/main.cpp`:

| Setting | Default | Meaning |
|---|---|---|
| `AP_SSID` | `BoothCounter` | Wi-Fi network name |
| `AP_PASS` | `craftshow` | starting Wi-Fi password, used until you change it on the page |
| `DEFAULT_NEAR_RSSI` | `-70` | "near" threshold in dBm (also settable from the page) |
| `DEFAULT_STOP_SEC` | `30` | seconds near that count as a stop (also settable from the page) |
| `STOP_GAP_SEC` | `20` | a stay carries on if the device goes unheard for up to this long |
| `STATIONARY_MIN` | `20` | minutes in a row after which a device is ignored |
| `VISIT_GAP_MIN` | `3` | minutes away after which a device's return is a new visit |
| `FORGET_MIN` | `30` | minutes unheard before a device is forgotten |
| `RESUME_MAX_SEC` | 4 hours | off for less than this = the same show carries on |
| `UNIQUE_MAX` | `7000` | most unique devices counted per show (the page then shows `7000+`) |
| `LED_PIN` / `LED_ACTIVE_LOW` / `LED_IS_RGB` | `8` / `true` / `false` | status LED |
| `SCAN_SECONDS` | `5` | length of each BLE scan |
| `MAX_PER_MIN` / `MAX_TRACKED` | `400` / `512` | device limits per minute / across minutes |

## Tests

Runs the firmware source on a PC with simulated devices and power cuts (needs `g++` on Linux, macOS or WSL):

```bash
g++ -std=c++17 -Itests/host tests/host/test_counter.cpp -o /tmp/test_counter && /tmp/test_counter
```
