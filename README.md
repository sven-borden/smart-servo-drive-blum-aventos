# smart-servo-drive-blum-aventos

Auto-close add-on for a Blum AVENTOS HF top lift with SERVO-DRIVE: an ESP32 device that notices when the flap has been opened and sends the drive a close command five minutes later. Later: a 3D-printed OpenSCAD enclosure.

## Status

Last change: 2026-12-27. The same status as a page: `docs/status.html`, published at https://claude.ai/artifact/Wm9CvWSQ2THb4oX3YC8GJZ (private page, owner only).

The hardware is identified, and how its parts talk is known from documents, source code and now two cabinet runs. A test at the cabinet showed no Bluetooth LE advertising at switch presses. nRF24L01 modules were bought on 2026-12-19 (HORNAXYS, AliExpress, very likely clones). The perfboard is soldered and the module answers. **The core of Stage 1 is passed: the board can control the drive without pairing.** On 2026-12-27 the talk test (`firmware/nrf24_check`) replayed the switch's own recorded "close" message and the flap closed. The drive acknowledges this clone module on `DD 51 A7 F3 01` and `02` (4 of 4 rounds, low and high power), so the clone acknowledgement problem did not appear here. What remains in Stage 1 is to confirm a plain replay holds over many presses and to settle how many channels or modules one flap needs; a repeat test is being built for that. The plan (draft 1.1, 2026-11-05) still waits for the owner's decisions D1–D10; the board question (D4) is settled in practice by the ESP32-C6 dev board on hand.

Decoded from the recordings (`research/cabinet/`): each press sends a short frame (0x0A, button down) then a long frame (0x0B, button up). The long frame carries a press counter (+1 per press), the battery voltage (~3070 mV), and a hold time (120–220 ms). The command byte (byte 12) is `0x10` on open **and** close presses, so the switch sends only a toggle; a replay on a closed flap would probably open it, which is why Stage 2 needs a reed sensor for the flap's real state. A push on the front sends the same frame as a switch press (the flap presses the switch). The replayed message was 2–3 presses old and still accepted, so the drive does not strictly check the counter.

| Stage | Gate | State |
|---|---|---|
| 0 Identify and observe | G0 | Partly done. Known: lift type, drive generation, switch part number, switch radio chip. Open: drive label photo, three of the four quick tests, reed placement, power supply label, decisions. |
| 1 Radio feasibility spike | G1 | **Core gate passed.** Perfboard built, module answers (`docs/stage1-wiring.html`, `firmware/nrf24_check/`). Done: the Bluetooth LE scan; the cabinet test (Blum frames heard, 2026-12-26); the talk test (drive acknowledges this module; replayed close moved the flap, 2026-12-27). Open: confirm replay holds over time (repeat test), one-channel vs multi-module listening, the BLE scan with the drive in Link mode. Pairing (Port-Net route) not needed since replay works. |
| 2 Device build and soak | G2 | Not started |
| 3 OpenSCAD enclosure | G3 | Not started |

Next: the repeat test of `nrf24_check` at the Blum (several replays between real presses, one on a closed flap), then the Stage 2 build with a reed sensor.

## Files

- `docs/plan.md` – recommended architecture, staged plan with go/no-go gates, bill of materials, safety measures, decisions D1–D10 and home checks. Published page: https://claude.ai/artifact/RrvkGMAwSHqTvnYmhZUmpy
- `research/README.md` – research index and condensed findings with status tags.
- `research/verification.md` – the 14 key claims with verdicts, corrected wording, evidence and sources; critic output; open questions.
- `research/raw/` – raw findings per research angle (evidence quotes, negative results, open questions) and the merged key claims.
- `research/ble_scan/` – the recording of the Bluetooth LE test at the cabinet (2026-11-24); `research/photos/` – the owner's photos of the switch in the cabinet, its circuit board and the drive panel.
- `research/aventos-auto-close-plan.html` – standalone copy of the plan page.
- `research/cabinet/` – the recordings from the three cabinet visits: `2026-12-26-r007.log` and `c007.bin` (cabinet test, 7 frames heard), `2026-12-27-r012.log` and `c012.bin` (talk test, the replay closed the flap), `2026-12-28-r016.log` and `c016.bin` (repeat test, 5 of 5 replays moved the flap and the drive told its position). The `.log` files are the full on-board text; the `.bin` files are the raw radio captures as hex, one per line, decodable with `firmware/nrf24_check/esb.h`.
- `docs/status.html` – the project status page (Borden style), published as a private artifact. Built from the two recordings in `research/cabinet/`.
- `docs/stage1-wiring.html` – schematic, perfboard layout, wiring table and build steps for the MuseLab nanoESP32-C6 and the nRF24L01 (pins: CE GPIO1, CSN GPIO7, SCK 10, MOSI 0, MISO 11).
- `firmware/nrf24_check/` – radio test with a phone page: the guided cabinet test (Blum channels 4, 10, 52; raw captures kept on flash; run on 2026-12-26) and the guided talk test (exact listening on Blum's addresses, acknowledgement check, replay of a recorded close after confirmation), plus module check, scan, watch, sniffer and the clone self-test. Tested on a computer against a simulated radio, and on the board at home.
- `firmware/ble_scan/` – ESP32-C6 sketch that listens for Bluetooth LE advertisements from the switch and drive (passive scan, no wiring). Runs without a computer: it records to its own flash and has a Wi-Fi page for a phone. Run at the cabinet on 2026-11-24: no Bluetooth LE advertising followed five switch presses (recording in `research/ble_scan/`); the drive in Link mode is not tested yet.

## Key facts in one breath

Blum's switch and drives talk Nordic Enhanced ShockBurst (nRF24L01+-compatible; the switch's own chip is an nRF52805) on 2404/2410/2452 MHz (the drive's FCC test report lists exactly these three), not Bluetooth; this clone module heard the switch and the drive acted on a replayed close (2026-12-27), so the device can work by replaying the switch's own message without pairing (an open-source library can also join the drive as a virtual synchronised drive, now a fallback rather than the plan); the switch itself only sends a toggle trigger, so the device must know the flap's state (reed sensor) before it replays; a push on the front sends the same frame as a switch press because the flap presses the switch; no Blum drive has a wired input and Blum offers no timer.
