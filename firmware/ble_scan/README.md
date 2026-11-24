# ble_scan: does the Blum switch or drive use Bluetooth LE?

A passive Bluetooth LE scan for an ESP32-C6. The board only listens; it sends nothing and needs no wiring. It answers one open question from the research: the switch's chip (Nordic nRF52805) can do Bluetooth LE as well as Nordic's proprietary 2.4 GHz mode, so does the switch or the drive ever advertise over Bluetooth LE?

Status (2026-11-24): compiles without warnings for `XIAO_ESP32C6` and `ESP32C6 Dev Module` on the esp32 Arduino core 3.3.13 with arduino-cli 1.6.0. Flashed to the owner's board (ESP32-C6 dev board with two USB-C ports, 16 MB flash, on its native USB port) and run at a desk: the baseline found 42 devices from 5,323 adverts in 30 s with none dropped, and the list command and a `NEAR` line worked. The test at the Blum switch and drive is still to do.

## Build and flash

Core version: use a 3.3.x core, not 4.x. Core 4.0 replaced the Bluetooth API and the sketch stops with a clear error there. Arduino's default board index currently offers 3.3.12 as the newest (not tried with this sketch); Espressif's own index offers 3.3.13 and, as its newest, 4.0.0.

Select your exact board. The `XIAO_ESP32C6` definition also switches the XIAO to its built-in antenna.

### arduino-cli (installed on this Mac with core 3.3.13)

Plug the board in, find its port, then build, upload and open the monitor. Replace the port with the one `board list` shows; a native USB port appears as `/dev/cu.usbmodem…`.

```bash
arduino-cli board list
```

```bash
arduino-cli compile --upload --fqbn esp32:esp32:esp32c6:CDCOnBoot=cdc -p /dev/cu.usbmodem31401 firmware/ble_scan
```

```bash
arduino-cli monitor -p /dev/cu.usbmodem31401 -c baudrate=115200
```

That board name is for the owner's dev board on its native USB port. For a Seeed XIAO, use `--fqbn esp32:esp32:XIAO_ESP32C6`. The sketch is already on the owner's board, so only the monitor command is needed until the code changes.

### Arduino IDE 2

1. Boards Manager, "esp32 by Espressif Systems", pick a 3.3.x version in the version list.
2. Open `ble_scan.ino` and select the board ("XIAO_ESP32C6" or "ESP32C6 Dev Module").
3. If the board has only its native USB port, set Tools, "USB CDC On Boot" to Enabled. XIAO boards have this on already.
4. Upload, then open the Serial Monitor at 115200 baud with line ending "Newline".

## Procedure

Keep the board on its USB cable (a laptop or a power bank with a phone serial app both work) so it can be carried to the cabinet.

1. Start the sketch away from the switch and wait 30 s for `baseline done`. Devices already around are learned and stay quiet in the log from then on.
2. Switch: hold the board within a hand's width of the Blum switch. Type `press 1` and Enter, press the switch, wait 10 s. Repeat three or four times.
3. Drive: hold the board next to the drive unit for 20 s and watch for a `NEAR` line, then press the switch once more from there. Optional: repeat while the drive is in Link mode. The research notes do not say how Link mode ends when no switch is pressed, so look that up in Blum's instructions before pressing Link.
4. Type `l` and Enter for the table of all devices. The strongest signals are at the bottom.
5. Copy the whole log into `research/` so the result is kept.

## Reading the log

| Line | Meaning |
|---|---|
| `NEW` | A device that was not there during the baseline, received at -70 dBm or stronger. |
| `AGAIN` | A `NEW` device that was silent for 3 s or more and transmits again. |
| `NEAR` | Any device, baseline or not, received at -50 dBm or stronger. |
| `MARK` | Text you typed. |
| `INFO` | Baseline and a "still listening" line every 30 s. |

Each device line gives the address, the address kind, the signal strength, the advert type, the number of adverts so far, a name and manufacturer ID if the advert carries them, and the raw advert bytes.

- **A Blum part speaks Bluetooth LE** if `NEW` or `AGAIN` lines follow your `MARK` lines within a second or two, press after press, or if a `NEAR` line appears whenever the board is at the drive. A `rand-static` address or `company=0x0059 (Nordic Semiconductor)` makes it more likely, since both are typical for Nordic firmware. A `connectable` advert would mean there is something to connect to, such as an app interface.
- **Nothing lines up with the presses:** no Bluetooth LE advertising was seen. This supports a link that is only proprietary 2.4 GHz, but it does not prove it. The parts could advertise only in a mode this procedure does not reach, or use Bluetooth 5 extended advertising, which this scan does not receive. The proprietary link itself is invisible here in every case: seeing it needs the nRF24L01+ module.
- **Noise to ignore:** `rand-private` addresses and `company=0x004C (Apple)` are phones, watches and laptops. New ones appear every few minutes because those addresses rotate.

## Settings

At the top of `ble_scan.ino`: `BASELINE_MS` (30 s), `PRINT_RSSI` (-70 dBm), `NEAR_RSSI` (-50 dBm), `QUIET_MS` (3 s). `b` and Enter redoes the baseline without a reset.
