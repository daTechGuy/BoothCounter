# BoothCounter Camera (Android)

Counts people walking past and stopping at your booth with a phone's camera. Person detection runs **on the phone** (Google MediaPipe, EfficientDet-Lite0); **no images or video are saved or sent anywhere** — only counts per minute.

Unlike the Bluetooth counter, it counts everyone — with or without a phone, including kids.

## What it counts

The screen shows the camera on the left (with the line, the shaded zone and a box around each person) and the numbers and settings on the right.

- **Passed** — someone crosses the yellow **counting line** (either direction). Counted once per person.
- **Stopped** — someone whose feet stay in the shaded **booth zone** (the part of the picture nearest the camera) for 8+ seconds. They also count as passed.
- **Draw rate** — stopped ÷ passed.

People are tracked between frames, with motion prediction so two people crossing each other, or someone briefly hidden, aren't double-counted or lost.

## Set up at a show

1. Put an old phone on a small tripod or clamp at the **front corner of your booth**, in landscape, pointing **across or along the aisle** so people walk across the picture. Don't point it at your payment area.
2. Open BoothCounter and allow the camera.
3. Adjust:
   - **Counting line** — drag it to the middle of the aisle.
   - **Booth zone starts** — the shaded area should cover where people stand when they're at your table.
   - **Stop after** — seconds in the zone that count as a stop (default 8).
4. Type the **show name**, tap **Start counting**, then **Dim** to black out the screen (tap to wake). Keep the phone on charge or a power bank (10,000 mAh+ for a full day).

Don't press the power button or switch apps — the camera stops when the app isn't on screen. If the phone restarts or the app is killed while counting, it starts a new session automatically when reopened; sessions with the same show name on the same day are merged in the report.

A small sign such as "Visitor counter – no images recorded" is a good idea; check the show's rules on cameras.

## Getting the data

**Share CSV** sends the log (email, Drive, etc.). One row per minute:

```
session,minute,local_time,show,passersby,stops,avg_in_view,peak_in_view
1,1,2026-11-21 09:00,Holiday Fair,8,1,1.40,4
```

Each row is written to storage as soon as the minute ends. Feed it to the report script with your sales export:

```bash
python tools/show_report.py booth-camera.csv --sales transactions.csv
```

## Build and install

Requires JDK 17 and the Android SDK (Android Studio installs both).

```bash
cd android
./gradlew assembleDebug
```

The first build downloads the person-detection model (~4.4 MB) from Google's MediaPipe model storage into `app/src/main/assets/`.

Install on a phone connected by USB with **USB debugging** on (Settings → About phone → tap Build number 7 times → Developer options → USB debugging):

```bash
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

Or copy `app-debug.apk` to the phone and open it (allow "install unknown apps").

Unit tests for the counting logic:

```bash
./gradlew testDebugUnitTest
```

## Accuracy notes

- Works best with people walking **across** the picture at 2–8 m, in decent light.
- Very crowded aisles (people overlapping heavily) undercount.
- Detection runs at roughly 5–15 frames per second depending on the phone; slower phones may miss people moving fast close to the camera — aim it further down the aisle.
- Check it once: count by hand for 10 minutes and compare with **Passed**.
