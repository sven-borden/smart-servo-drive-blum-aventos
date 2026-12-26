# nrf24_check: does the nRF24L01 work, and does it hear Blum?

Stage 1 radio test. It runs on the MuseLab nanoESP32-C6 with the nRF24L01 wired as in `docs/stage1-wiring.html`: CE GPIO1, CSN GPIO7, SCK GPIO10, MOSI GPIO0, MISO GPIO11, all on the board's right header. An optional second module for `self`: CE GPIO22, CSN GPIO23, same SPI wires. Plug USB into the port marked ESP32C6, not CH343.

Its main job is the **cabinet test**: a guided run of about 4 minutes at the Blum cabinet, driven from a phone, that records enough to tell afterwards why it heard what it heard, without going back.

## Status (2026-12-26)

| What | How it was checked |
|---|---|
| ESB frame decoder (`esb.h`) and test bookkeeping (`cabinet.h`) | `test/run.sh`: CRC check value, every bit offset, the pipe 1 path, 0 false Blum frames in 200 000 random captures |
| Whole sketch, ten cabinet situations | `test/run.sh` runs the sketch against a simulated radio: no Blum; bursty background from other devices (must not count as Blum); Blum on ch 4 at 1 Mbps; Blum on ch 52 at 2 Mbps; a signal the decoder cannot read; no module; a clone that refuses the 2-byte address; a module that drops out mid-test; a drive that transmits on a push; manual commands. Each gives the expected verdict |
| Phone page | Checked in a browser against a stand-in server: step card, countdown, full-screen prompt, summary; no script errors |
| Earlier version on the board | 2026-12-26, ffb21f8: module A answers; Wi-Fi page works on the owner's phone; `watch` quiet with no Blum near; `sniff` on ch 4 gets 374 raw captures in 8 s, so this clone accepts the 2-byte listening address |
| This version on the board | See the latest commit message |
| A real Blum frame | Not yet: that is what the cabinet test is for |

## Build

Arduino IDE or arduino-cli with the esp32 core 3.x and the RF24 library by TMRh20 (1.4.8 or newer; written against 1.6.2). `sketch.yaml` selects USB CDC on boot and the no-OTA partition table, which leaves about 1.9 MB of flash for recordings.

```
arduino-cli lib install RF24
arduino-cli compile firmware/nrf24_check
arduino-cli upload -p <port> firmware/nrf24_check
arduino-cli monitor -p <port> -c baudrate=115200
firmware/nrf24_check/test/run.sh        # computer-side tests, about 1 minute
```

## The cabinet test

### Before you go

- Flash this version, then check at home that the phone still finds `blum-radio`: the board's Wi-Fi moved to Wi-Fi channel 13. If the phone does not see it, say so: channel 6 is the other clear choice.
- Optional rehearsal at home: run the test once without Blum. It should end with "Blum frames: none, and the power detector saw nothing consistent". That also shows how often the surroundings fool the detector.
- Bring a USB charger or a power bank and a cable. A power bank that switches itself off at low current would cut the test; the log then shows a gap and the next start says why the board restarted.

### At the cabinet

1. Close the flap. Put the board near the drive, its antenna (the end of the radio module that sticks out past the board) in the open, not against metal.
2. Power it. On the phone, join `blum-radio` (password `blumradio`) and open `http://192.168.4.1`. iOS warns that the network has no internet: stay on it. Set the phone's auto-lock to 5 minutes or more.
3. Tap **Start cabinet test**. You should hear a beep; if not, check the silent switch (the screen and the LED still prompt).
4. Follow the card. When it says so, a full-screen prompt appears with a beep, and the board's LED lights: **green = press the switch**, **yellow = push the front**. It blinks for 3 s before. Hold the switch within about 1 m of the board.
5. After each press, tap **The flap moved** or **It did not move**. This tells the summary whether the switch did its job.
6. At the end the page shows the summary. Screenshot it and send it, with `rNNN.log` and `cNNN.bin` from the Recordings list if you can. If not, bring the board home: I can read both over USB (`dump`).

No phone? Hold the BOOT button for 2 s to start the test, and follow the LED.

### The steps

| Step | Time | You do | What it finds out |
|---|---|---|---|
| 1 Check | 3 s | Nothing | Module answers; 252 register writes read back (wiring); data rates accepted; why the board last started (brownout?); flash space |
| 2 Quiet | 25 s | Nothing | Other signals near Blum's channels (scan of all 126 channels); the background on channels 4, 10, 52; whether the listening mode works (raw captures per second); frames the drive sends on its own |
| 3 Hop | 40 s | Press the switch twice | Which of channels 4, 10, 52 the switch uses: the board hops between them, 4 ms each |
| 4 Stay | 40 s | Press twice | Every frame on the busiest channel from step 3 (channel 4 if nothing showed) |
| 5 2 Mbps | 40 s | Press twice | Only if no frame yet: the faster data rate |
| 6 Wi-Fi off | 46 s | Press twice, on the LED | Only if no frame yet: the board's own Wi-Fi off, to rule it out. The page keeps counting and beeping on its own, then reconnects |
| 7 Front push | 40 s | Push the front, then press the switch | Whether the drive transmits when the flap is pushed open |
| Summary | | Read | A verdict per question, and the next step |

At most 10 flap moves, which is Blum's limit for the drive (10 moves in 10 minutes); 6 if frames turn up at once.

### What the board records

- `rNNN.log`: every line, as text. Each step ends with its result per channel and press, and a timeline of the power detector, one character per 250 ms, with the prompts marked.
- `cNNN.bin`: the raw captures of the radio (40 bytes each: time, channel, data rate, pipe, detector, step, 32 raw bytes), from 1 s before to 6 s after each prompt and for the first 10 s of the quiet step. The rest is mostly noise (the listening mode catches about 240 a second) and would fill the flash. It downloads from the page as hex text. If Blum turns out to use a frame format the decoder does not expect, these captures can be decoded again on a computer.
- Both survive a power cut; one pair per power-up; about 1.9 MB of flash in all (the page shows what is left; **Delete all recordings** frees it). A test needs about 1 MB for its raw captures: at its start the board deletes older `cNNN.bin` files, oldest first, until there is room. Text logs are kept.

### How the summary decides

- **Frames.** A frame with an address starting with `DD` is Blum. Any other address counts only once it has come back after two different presses: random noise makes one CRC-valid frame about every 10 000 captures (`test/test.cpp`). Addresses made only of `00`, `FF`, `55` and `AA` are what noise looks like to this receiver and never count.
- **Power detector.** It flags a 250 ms window as busy when its count is above what 95 % of the windows away from the prompts reach. A press counts as a signal when at least 4 of the 28 windows around it are busy and that many would happen by chance less than once in 1000. The summary believes the detector on a channel only if it saw at least two presses there and most of them. One busy moment proves nothing in this band: the first run at home (2026-12-26) had single bursts of 30 to 80 events from other devices, which the earlier test took for Blum.

### LED

| LED | Meaning |
|---|---|
| Green, steady | Press the switch now (blinking: in a moment) |
| Yellow, steady | Push the front now (blinking: in a moment) |
| Green blip every 2 s | Idle, module answers |
| Red blinking | Module A does not answer |
| Blue blinking | Listening or watching |
| Cyan | Scanning |
| White flash | A frame (sniff) or a signal (watch) |
| Purple flash | Mark |

## Commands

From the page (Manual tools), or typed in the serial monitor at 115200 baud.

| Command | What it does | Sends? |
|---|---|---|
| `test` | The cabinet test. Holding BOOT for 2 s does the same; holding it again stops it. | No |
| `skip` | Ends the current step of the test and goes on. | No |
| `i` | Asks both modules for their registers. Runs at start-up too. | No |
| `scan` | Carrier detect over channels 0–125, 100 sweeps, about 11 s. | No |
| `watch` | Learns the background for 5 s, then hops over channels 4, 10, 52 and prints a line for each burst above it. Catches long transmissions; single short frames only sometimes. | No |
| `sniff` | Listens on channel 4 and prints every frame with a valid CRC whose address starts with `DD`. | No |
| `sniff 52`, `sniff all`, `sniff all 2m` | Another channel; hopping over 4, 10 and 52; at 2 Mbps. | No |
| `stop` | Ends the test, scan, watch or sniff. Enter alone does the same. | No |
| `any` | Manual sniff also prints frames with other addresses. | No |
| `self` | Needs a second module (CE GPIO22, CSN GPIO23). Each module in turn sends 8 test packets on channel 80 (2480 MHz) at the lowest power; the other reads the NO_ACK bit as it was on air. | Yes, ch 80 |
| `m <note>` | Puts a mark in the log. A short press on BOOT too. | No |
| `files` | Lists the recordings. | No |
| `dump r004.log`, `dump c004.bin` | Prints a recording to the serial port only (the raw file as hex lines), so a computer can save it. | No |
| `erase` | Deletes all recordings. | No |

## How the sniffer works

The chip gets a 2-byte address with its own CRC off, so it hands over 32 raw bytes whenever those two bytes go by, most of them noise. `esb::decode()` keeps the captures that hold a frame with a 5-byte address and a valid CRC-16. Three pipes listen at once:

- pipe 0, on air `00 AA`: the noise and preamble in front of any frame (Travis Goodspeed's method, 2011); catches every address, at any bit offset up to 16;
- pipe 1, on air `AA DD`: the preamble and the first byte of a Blum address; it does not depend on what the transmitter sends before its preamble, which matters with Blum's nRF52805 switch;
- pipe 2, on air `AA 00`: pipe 0 for a chip that sends the address low byte first.

Frames with an address that does not start with `DD` count only once they come after two different presses (see How the summary decides): a real transmitter repeats its address at each press, noise does not.

Blum's drive 23.A001 is certified for three channels, 2404, 2410 and 2452 MHz (FCC test report of W95-23A001, GFSK, Nordic Enhanced ShockBurst), hence channels 4, 10 and 52. The board's own Wi-Fi uses Wi-Fi channel 13 (2461–2483 MHz) at 8.5 dBm, clear of all three.

## Why the self-test

Blum's link uses dynamic payloads and acknowledgements. Si24R1 clones of the nRF24L01+ are reported to send the NO_ACK bit inverted in that mode (research note 13 in `docs/plan.md`). The drive would then see every packet from the clone as "no acknowledgement wanted". `self` measures that bit directly: one module sends packets that ask for an acknowledgement and packets that ask for none, and the other module, listening on the first 3 address bytes with its CRC off, reads the control field raw. It also prints in which byte order the address goes on air.
