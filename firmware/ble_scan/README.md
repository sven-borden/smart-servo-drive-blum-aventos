# ble_scan: does the Blum switch or drive use Bluetooth LE?

A passive Bluetooth LE scan for an ESP32-C6. The board only listens and needs no wiring. It answers one open question from the research: the switch's chip (Nordic nRF52805) can do Bluetooth LE as well as Nordic's proprietary 2.4 GHz mode, so does the switch or the drive ever advertise over Bluetooth LE?

It runs without a computer. Powered from a charger or power bank it scans and records to its own flash. The LED and the BOOT button replace screen and keyboard, and a Wi-Fi page for a phone can be switched on when wanted.

## Status (2026-11-24)

| What | How it was checked |
|---|---|
| Compiles without warnings (esp32 core 3.3.13, arduino-cli 1.6.0) | Built for the owner's board |
| Scan, baseline, `NEW` / `AGAIN` / `NEAR`, list | Run on the board at a desk |
| Recording, marks, device table, dump, erase | Run on the board over USB |
| A recording survives an abrupt reset | Run on the board: marks written 2 s before the reset were intact |
| Wi-Fi switches on and off, Bluetooth listening halves while it is on | Run on the board (advert rate 160/s, 79/s with Wi-Fi) |
| Automatic recording when powered without a computer | Simulated on a computer only |
| BOOT button: a short press sets a mark and starts a recording, a long press switches Wi-Fi on | Owner's run at the cabinet, powered from a phone: five button marks, the first one started the recording, and Wi-Fi was switched on during the run |
| LED colours | Simulated on a computer only |
| A phone joins the network, loads the page and downloads a recording | Owner's run at the cabinet: the page's clock line is in the log, and both files came from the page |
| Other web page requests (marks, erase, file-name checks) | Simulated on a computer only |
| The test at the Blum switch | Done: five switch presses, no Bluetooth LE advertising followed them. Recording and reading in `research/` ("Bluetooth LE scan at the cabinet") |
| The same test with the drive in Link mode | Still to do |

A phone on the USB port counts as a computer: powered from a phone the board does not start recording by itself (yellow blip) and waits for the first BOOT press. The device table still covers everything from power-up.

## Using it at the cabinet

A phone checklist for these steps, with timers and a notes summary: https://claude.ai/artifact/4FgrR3Z4UWgpm9bJh5Q469 (private page, owner only).

1. Plug the board into a USB charger or power bank near the cabinet. The LED blinks blue for 30 s while it learns the devices already around. Leave the Blum switch and drive alone during that time.
2. Green blips every 2 s mean it is listening and recording.
3. Press BOOT briefly (purple flash), then press the Blum switch. Wait 10 s. Repeat three or four times. The BOOT press puts a `MARK` in the recording, so events can be lined up with your presses later.
4. A white flash means a device appeared, came back after a silence, or is very close. A white flash right after each switch press is the sign to look for.
5. Hold the board next to the drive unit for 20 s.
6. Unplug it. Everything up to that moment is stored.

Optional control: plug it in for a minute in another room. Devices that are strong at the cabinet and absent there are in the kitchen.

### LED

| LED | Meaning |
|---|---|
| Blue blinking | Baseline, first 30 s |
| Green blip every 2 s | Listening and recording |
| Yellow blip | Listening, not recording (a computer or phone is on the USB port) |
| Red blip | Not recording: the flash or the current recording is full |
| White flash | `NEW`, `AGAIN` or `NEAR` event |
| Purple flash | `MARK` taken |
| Cyan flash, then dim blue between blips | Wi-Fi page switched on |

The LED is the RGB LED on GPIO 8 that ESP32-C6 dev boards normally have. If yours stays dark, the scan still works.

### BOOT button

- Short press: `MARK`. If nothing is being recorded, it also starts a recording.
- Hold for 2 s: Wi-Fi page on or off.

Do not hold BOOT while plugging the board in: that starts the chip's programming mode instead of the sketch.

## The Wi-Fi page

Hold BOOT for 2 s. On the iPhone join the network `blum-scan` (password `blumscan`) and open `http://192.168.4.1` in Safari. iOS will say the network has no internet; stay on it. If the page does not load, switch mobile data off for the moment.

The page shows the live events, the device table and the recordings (tap one to download it), and has a field to add a mark and buttons to start or stop a recording.

The board has a single radio. While the Wi-Fi page is on it listens for Bluetooth about half the time, so a single short transmission can be missed. For the cleanest result do the switch presses with Wi-Fi off and turn the page on afterwards to look at the result. The password is in this public repository; change `WIFI_PASSWORD` in the sketch if that matters to you.

## Getting the recordings onto the computer

Plug the board into the computer and open the monitor (see below). With a computer attached it does not start a new recording by itself.

- `d` + Enter prints every recording between `=== BEGIN` and `=== END` lines: the event log (`.log`) and the last device table (`.tab`).
- `erase` + Enter deletes them all. Old recordings are never deleted automatically; when less than 400 KB of the 1.9 MB is free, recording is refused (red blip) until you erase.

Copy the dump into `research/` so the result is kept.

## Reading the log

| Line | Meaning |
|---|---|
| `NEW` | A device that was not there during the baseline, received at -70 dBm or stronger. |
| `AGAIN` | A `NEW` device that transmits again after a silence of 3 s or more that its own advertising interval and usual pace do not explain. |
| `NEAR` | Any device, baseline or not, received at -45 dBm or stronger. |
| `MARK` | BOOT press, typed text or a mark from the page. |
| `WIFI` | Wi-Fi page switched on or off. |
| `INFO` | Baseline, a "still listening" line every 30 s, and the phone's clock when the page was opened. |

Times are seconds since power-up. Each device line gives the address, the address kind, the signal strength, the advert type, the number of adverts so far (`n=`), a name and manufacturer ID if the advert carries them, and the raw advert bytes.

- **A Blum part speaks Bluetooth LE** if `NEW` or `AGAIN` lines follow your `MARK` lines within a second or two, press after press, with `n=` rising only around the presses. A `rand-static` address or `company=0x0059 (Nordic Semiconductor)` makes it more likely, since both are typical for Nordic firmware. A `connectable` advert would mean there is something to connect to, such as an app interface.
- **A drive that advertises all the time** would already be there during the baseline and print nothing. It shows in the device table as a strong device at the cabinet that is missing in the control recording from another room.
- **Nothing lines up with the presses:** no Bluetooth LE advertising was seen. This supports a link that is only proprietary 2.4 GHz, but it does not prove it. The parts could advertise only in a mode this procedure does not reach, or use Bluetooth 5 extended advertising, which this scan does not receive. The proprietary link itself is invisible here in every case: seeing it needs the nRF24L01+ module.
- **Noise to ignore:** `rand-private` addresses and `company=0x004C (Apple)` are phones, watches and laptops. New ones appear every few minutes because those addresses rotate.

## Build and flash

Core version: use a 3.3.x esp32 core, not 4.x. Core 4.0 replaced the Bluetooth API and the sketch stops with a clear error there. Arduino's default board index currently offers 3.3.12 as the newest (not tried with this sketch); Espressif's own index offers 3.3.13 and, as its newest, 4.0.0.

The sketch needs a flash layout with a 2 MB program area: "No OTA (2MB APP/2MB SPIFFS)". The default layout is too small since the Wi-Fi page was added.

### arduino-cli (installed on this Mac with core 3.3.13)

`sketch.yaml` holds the board settings for the owner's board, so no board name is needed on the command line. Replace the port with the one `board list` shows; a native USB port appears as `/dev/cu.usbmodem…`. Close any open monitor before uploading: it holds the port.

```bash
arduino-cli board list
```

```bash
arduino-cli compile --upload -p /dev/cu.usbmodem31401 firmware/ble_scan
```

```bash
arduino-cli monitor -p /dev/cu.usbmodem31401 -c baudrate=115200
```

For a Seeed XIAO, add `--fqbn esp32:esp32:XIAO_ESP32C6:PartitionScheme=no_ota` (compiles; never run on a XIAO).

The first start after a change of flash layout prints three `esp_littlefs` error lines while it formats the storage. That is expected.

### Arduino IDE 2

1. Boards Manager, "esp32 by Espressif Systems", pick a 3.3.x version in the version list.
2. Open `ble_scan.ino` and select the board ("ESP32C6 Dev Module" or "XIAO_ESP32C6").
3. Tools, "Partition Scheme": "No OTA (2MB APP/2MB SPIFFS)".
4. If the board has only its native USB port, set Tools, "USB CDC On Boot" to Enabled. XIAO boards have this on already.
5. Upload, then open the Serial Monitor at 115200 baud with line ending "Newline".

## Serial commands

| Command | Effect |
|---|---|
| `l` | List all devices, strongest signal at the bottom |
| `b` | Forget everything and redo the baseline |
| `r` | Start or stop a recording |
| `d` | Dump all recordings |
| `erase` | Delete all recordings |
| `w` | Wi-Fi page on or off |
| `h` | Help and storage use |
| any other text | `MARK` with that text |

## Computer-side test

`test/` holds a test that compiles the sketch against stand-in headers and drives it with made-up advertisements and a fake clock, button, file system and web requests. It needs a C++20 compiler (clang++ or g++) and no board. The rows marked "Simulated on a computer only" in the status table come from it.

```bash
sh firmware/ble_scan/test/run.sh
```

It checks the sketch's own logic. It cannot check the board's real Bluetooth, Wi-Fi, flash or USB behaviour.

## Settings

At the top of `ble_scan.ino`: `BASELINE_MS` (30 s), `PRINT_RSSI` (-70 dBm), `NEAR_RSSI` (-45 dBm), `QUIET_MS` (3 s), `WIFI_SSID`, `WIFI_PASSWORD`, `WIFI_CHANNEL` (11, clear of the three Bluetooth advertising channels).
