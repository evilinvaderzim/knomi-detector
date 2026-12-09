# Knomi Detector v0.1

A passive Wi-Fi/BLE signature radar for Elliott's **BigTreeTech Knomi V1.0**
(ESP32-WROVER-E, 1.28" 240×240 GC9A01 round display) — built 2026-12-08
because Dragon Detector only ships ESP32-S3 builds and cannot run on
this classic-ESP32 board. This is an original, smaller firmware in the
same spirit, written for the exact hardware in hand.

## What it does

- Alternates **passive BLE advertisement scans** (4 s) with **Wi-Fi
  network scans**. Classic ESP32 shares one 2.4 GHz radio, so the scans
  take turns instead of fighting. It never connects to anything and
  never transmits probes beyond a normal Wi-Fi scan.
- Matches what it hears against publicly documented signatures:
  - **FLOCK** — `Flock-…` / `flocknet` SSIDs, Flock Safety's IEEE OUI
    `b4:1e:52`, BLE names (Flock / Penguin / Pigvision / FS Ext Battery),
    BLE company ID `0x09C8`
  - **RAVEN** — BLE service UUIDs `0x3100`–`0x3500`
  - **AXON** — `AB2-` / `AB3-` / `AB4-` / `AXON-` SSIDs, BLE name match
  - **GLASSES** — BLE service UUID `0xFD5F` (Meta camera glasses)
  - **TRACKER** — Apple company ID `0x004C` + Find My payload type `0x12`
  - **SKIMMER?** — classic Bluetooth module names (HC-05/06/03, RN42, BT04-A)
- **Radar screen** — every device heard in the last 2 minutes as a dot.
  Radius = signal strength (RSSI), **not distance**. Bearing is a stable
  hash of the MAC so dots don't jump around; it is not a real direction.
  Grey = unmatched, coloured = signature match, bigger = matched.
- **List screen** — strongest matches with type, signal, confidence, name.
- **Stats screen** — counts per type, scan counts, uptime, free heap.
- **Alert** — a fresh high-confidence FLOCK/RAVEN/AXON match takes over
  the screen for 5 s and blinks the backlight.
- Serial at 115200 prints one CSV line per detection:
  `millis,radio,type,confidence,rssi,mac,name`

Confidence is a simple heuristic score so strong evidence outranks weak
evidence. **A match is an observable wireless signature, not proof** of
what a device is, who owns it, or that it is recording. Silent devices,
Bluetooth Classic, and 5/6 GHz Wi-Fi are not covered. Only test
devices/networks you own or are authorized to test; follow local laws.

Signature facts cross-checked 2026-12-08 against public detector
documentation (SquachWatch-CYD, flock-detection, flockdar READMEs).
No code was copied from those projects.

## Controls

The Knomi V1 has exactly one button:

- **BOOT tap** — next screen (Radar → List → Stats)
- **BOOT hold 1 s** — clear the device list

## Hardware notes (verified, not guessed)

Display pins from BigTreeTech's official firmware source, checked
2026-12-08:

- `src/pinout_knomi_v1.h`: MOSI 23, SCLK 18, CS 5, DC 19, RST 4,
  backlight 2, BOOT 0
  https://github.com/bigtreetech/KNOMI/blob/firmware/src/pinout_knomi_v1.h
- `src/tft_setup.h`: GC9A01 driver, 240×240, inversion off
  https://github.com/bigtreetech/KNOMI/blob/firmware/src/tft_setup.h

SPI runs at 40 MHz here instead of the stock 80 MHz — safer margin.
There is no touch, no speaker, and no exposed GPIO header on this
board, so no GPS/SD/extra radios without soldering to the module.

## Flash it

⚠️ Flashing overwrites the stock Knomi printer UI. Stock firmware
binaries live in the official repo's `KNOMI1/Firmware` folder if you
ever want them back: https://github.com/bigtreetech/KNOMI

1. Install VS Code + the PlatformIO extension (or `pip install platformio`)
   on squarefpv or any PC.
2. Unzip/open this `knomi-detector` folder.
3. Hold **BOOT** on the Knomi, plug in a USB-C **data** cable, release BOOT.
   (If no COM port appears, install the CH340 driver.)
4. Upload: `pio run -e knomiv1 -t upload`
5. Optional: `pio device monitor` at 115200 to watch detections roll in.

Power it afterwards from USB-C or the 5–24 V MX1.25 connector.

## If the screen stays black

Check in order: backlight (GPIO 2), BOOT held while plugging in, COM
port/driver, then lower `SPI_FREQUENCY` to `27000000` in
`platformio.ini` and reflash.

## Status / honesty box

Compile-checked by Merlin on 2026-12-08 (PlatformIO,
espressif32@6.4.0, SUCCESS: 1,518,049 bytes flash, 48.3% of the
3 MB app slot, 19.2% RAM); **not yet flashed on real hardware** — no Knomi is attached to Muse, so the first real test is
on Elliott's bench. Tell Merlin what the screen shows (or send a
photo) and v0.2 gets tuned from that: rotation, colours, scan timing,
signature additions.
