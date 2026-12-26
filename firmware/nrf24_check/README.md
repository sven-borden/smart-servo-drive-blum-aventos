# nrf24_check: does the nRF24L01 work, and does it hear Blum?

First test for the Stage 1 radio. It runs on the MuseLab nanoESP32-C6 with the nRF24L01 wired as in `docs/stage1-wiring.html`: CE GPIO1, CSN GPIO7, SCK GPIO10, MOSI GPIO0, MISO GPIO11, all on the board's right header. An optional second module for `self`: CE GPIO22, CSN GPIO23, same SPI wires. Plug USB into the port marked ESP32C6, not CH343.

## Status (2026-12-19)

| What | How it was checked |
|---|---|
| ESB frame decoder and CRC (`esb.h`) | Computer-side test: `test/run.sh` passes, 0 false frames in 200 000 random captures |
| Compiles for the ESP32-C6 | ffb21f8 on the owner's Mac: no errors or warnings with --warnings all, 1 107 289 bytes program (52 %), 53 496 bytes RAM (arduino-cli 1.6.0, esp32 core 3.3.13, RF24 1.6.2): no errors, no warnings with --warnings all; 290 532 bytes program, 16 000 bytes RAM |
| On the board | 2026-12-26, ffb21f8 over USB: module A answers, full details print; Wi-Fi network and recording start; `watch` learns the background and then stays quiet with no Blum near (12 s); `sniff` on ch 4 gets 374 raw captures in 8 s, so the clone accepts the 2-byte promiscuous setup, and 0 frames (no Blum near). Not tried yet: the page on a phone, a real Blum frame, `self` |
| Wi-Fi page | Page script checked in a browser against a stand-in server: no errors |

## Build

Arduino IDE or arduino-cli with the esp32 core 3.x and the RF24 library by TMRh20 (1.4.8 or newer; written against 1.6.2).

```
arduino-cli lib install RF24
arduino-cli compile firmware/nrf24_check
arduino-cli upload -p <port> firmware/nrf24_check
arduino-cli monitor -p <port> -c baudrate=115200
```

## At the cabinet, with a phone

The board needs no computer. Power it from a USB charger or a power bank near the cabinet (either USB-C port works for power).

1. On the phone, join the Wi-Fi network `blum-radio` (password `blumradio`) and open `http://192.168.4.1` in Safari. iOS warns that the network has no internet: stay on it, and switch mobile data off if the page does not load.
2. **Watch ch 4 / 10**, wait the 5 s while it learns the background (do not press), then press the Blum switch a few times, 5 s apart. Each press should print `signal on ch 4`. This only uses the chip's signal detector, so it works whatever the clone does, but other 2.4 GHz traffic can trigger it too: a line at each press and none between presses is the evidence.
3. **Sniff ch 4**, then press the switch again. Each press should print frames with an address starting `DD` and a Blum frame type (wake, move).
4. **Scan all channels** while pressing the switch: the bar chart shows channels 4 and 10 in wine red.
5. Type a note and tap **Mark** before each press ("press 1, flap opens"), so the log lines up with what happened. The BOOT button on the board also sets a mark.
6. Download the recording from the list at the bottom, or later over USB. Every line is stored on the board's flash, one recording per power-up.

The board's own Wi-Fi runs on Wi-Fi channel 11 (2451–2473 MHz), far from Blum's 2404 and 2410 MHz.

### LED

| LED | Meaning |
|---|---|
| Green blip every 2 s | Idle, module answers |
| Red blinking | Module A does not answer |
| Blue blinking | Watching or sniffing |
| Cyan | Scanning |
| White flash | A signal (watch) or a frame (sniff) |
| Purple flash | Mark |

## Commands

From the page, or typed in the serial monitor at 115200 baud.

| Command | What it does | Sends? |
|---|---|---|
| `i` | Asks both modules for their registers. Runs at start-up too. | No |
| `scan` | Carrier detect over channels 0–125, 100 sweeps, about 11 s. | No |
| `watch` | Learns the background for 5 s, then hops between channels 4 and 10 and prints a line for each burst above it. | No |
| `sniff` | Listens on channel 4 and prints every ESB frame with a valid CRC whose address starts with `DD`, with Blum's frame type. | No |
| `sniff 10` | The same on channel 10, where pairing happens. | No |
| `stop` | Ends scan, watch or sniff. Enter alone does the same. | No |
| `any` | Sniff also prints frames with other addresses. | No |
| `self` | Needs a second module (CE GPIO22, CSN GPIO23). Each module in turn sends 8 test packets on channel 80 (2480 MHz) at the lowest power; the other reads the NO_ACK bit as it was on air. | Yes, ch 80 |
| `m <note>` | Puts a mark in the log. | No |
| `erase` | Deletes all recordings. | No |

## How the sniffer works

The chip gets a 2-byte address (`00 AA` in both byte orders, on pipes 0 and 1) that matches the noise and preamble in front of a real frame, and its own CRC is off. It then hands over many 32-byte captures, most of them noise. `esb::decode()` keeps the ones that hold a frame with a 5-byte address and a valid CRC-16, at any bit offset up to 16. The method is Travis Goodspeed's (2011). It has not been tried on these clones: if `scan` shows channel 4 busy at a switch press and `sniff` prints nothing, the method needs another look, not the Blum.

## Why the self-test

Blum's link uses dynamic payloads and acknowledgements. Si24R1 clones of the nRF24L01+ are reported to send the NO_ACK bit inverted in that mode (research note 13 in `docs/plan.md`). The drive would then see every packet from the clone as "no acknowledgement wanted". `self` measures that bit directly: one module sends packets that ask for an acknowledgement and packets that ask for none, and the other module, listening on the first 3 address bytes with its CRC off, reads the control field raw. It also prints in which byte order the address goes on air.
