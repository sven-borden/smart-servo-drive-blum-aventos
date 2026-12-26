# nrf24_check: does the nRF24L01 work, and does it hear Blum?

First test for the Stage 1 radio. It runs on the MuseLab nanoESP32-C6 with the nRF24L01 wired as in `docs/stage1-wiring.html`: CE GPIO1, CSN GPIO7, SCK GPIO10, MOSI GPIO0, MISO GPIO11, all on the board's right header. An optional second module for `self`: CE GPIO22, CSN GPIO23, same SPI wires. Plug USB into the port marked ESP32C6, not CH343.

## Status (2026-12-19)

| What | How it was checked |
|---|---|
| ESB frame decoder and CRC (`esb.h`) | Computer-side test: `test/run.sh` passes, 0 false frames in 200 000 random captures |
| Compiles for the ESP32-C6 | bc087a8 on the owner's Mac (arduino-cli 1.6.0, esp32 core 3.3.13, RF24 1.6.2): no errors, no warnings with --warnings all; 290 532 bytes program, 16 000 bytes RAM |
| On the board | 2026-12-26: module A answers and reports nRF24L01+; `scan` works (weak scattered activity, nothing on ch 4/10 without a switch press). `sniff` and `self` not run yet |

## Build

Arduino IDE or arduino-cli with the esp32 core 3.x and the RF24 library by TMRh20 (1.4.8 or newer; written against 1.6.2).

```
arduino-cli lib install RF24
arduino-cli compile firmware/nrf24_check
arduino-cli upload -p <port> firmware/nrf24_check
arduino-cli monitor -p <port> -c baudrate=115200
```

## Commands

Type in the serial monitor and press Enter.

| Command | What it does | Sends? |
|---|---|---|
| `i` | Asks both sockets for their registers. Runs at start-up too. | No |
| `scan` | Carrier detect over channels 0–125, 100 sweeps, about 11 s. Press the Blum switch during it: channel 4 should light up. | No |
| `sniff` | Listens on channel 4 and prints every ESB frame with a valid CRC whose address starts with `DD`, with Blum's frame type. Enter stops. | No |
| `sniff 10` | The same on channel 10, where pairing happens. | No |
| `any` | Sniff also prints frames with other addresses. | No |
| `self` | Needs two modules. Each one in turn sends 8 test packets on channel 80 (2480 MHz) at the lowest power; the other reads the NO_ACK bit as it was on air. | Yes, ch 80 |

## How the sniffer works

The chip gets a 2-byte address (`00 AA` in both byte orders, on pipes 0 and 1) that matches the noise and preamble in front of a real frame, and its own CRC is off. It then hands over many 32-byte captures, most of them noise. `esb::decode()` keeps the ones that hold a frame with a 5-byte address and a valid CRC-16, at any bit offset up to 16. The method is Travis Goodspeed's (2011). It has not been tried on these clones: if `scan` shows channel 4 busy at a switch press and `sniff` prints nothing, the method needs another look, not the Blum.

## Why the self-test

Blum's link uses dynamic payloads and acknowledgements. Si24R1 clones of the nRF24L01+ are reported to send the NO_ACK bit inverted in that mode (research note 13 in `docs/plan.md`). The drive would then see every packet from the clone as "no acknowledgement wanted". `self` measures that bit directly: one module sends packets that ask for an acknowledgement and packets that ask for none, and the other module, listening on the first 3 address bytes with its CRC off, reads the control field raw. It also prints in which byte order the address goes on air.
