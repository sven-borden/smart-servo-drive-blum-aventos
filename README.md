# smart-servo-drive-blum-aventos

Auto-close add-on for a Blum AVENTOS HF top lift with SERVO-DRIVE: an ESP32 device that notices when the flap has been opened and sends the drive a close command five minutes later. Later: a 3D-printed OpenSCAD enclosure.

## Status

Last change: 2026-12-26. The same status as a page: https://claude.ai/artifact/Wm9CvWSQ2THb4oX3YC8GJZ (private page, owner only).

The hardware is identified, and how its parts talk is known from documents and source code. A test at the cabinet showed no Bluetooth LE advertising at switch presses. nRF24L01 modules were bought on 2026-12-19 (HORNAXYS, AliExpress, very likely clones). The perfboard is soldered and the module answers. The guided cabinet test (`firmware/nrf24_check`) ran at the Blum on 2026-12-26 and heard the switch: 7 frames with a valid CRC, all to address `DD 51 A7 F3 01`, on channels 4 and 52 at 1 Mbps (a 7-byte and a 14-byte frame per press, each acknowledged by the drive). Nothing has been sent to the drive yet; the talk test in the same sketch is ready for that, flashed on the board and rehearsed at home on 2026-12-26 (1440 frames sent without a fault). The plan (draft 1.1, 2026-11-05) still waits for the owner's decisions D1–D10; the board question (D4) is settled in practice by the ESP32-C6 dev board on hand.

| Stage | Gate | State |
|---|---|---|
| 0 Identify and observe | G0 | Partly done. Known: lift type, drive generation, switch part number, switch radio chip. Open: drive label photo, three of the four quick tests, reed placement, power supply label, decisions. |
| 1 Radio feasibility spike | G1 | Perfboard built, module answers (`docs/stage1-wiring.html`, `firmware/nrf24_check/`). Done: the Bluetooth LE scan at switch presses; the cabinet test (Blum frames heard). Not done: the talk test (acknowledgements from the drive, replay of a close press), pairing with the drive, the BLE scan with the drive in Link mode. |
| 2 Device build and soak | G2 | Not started |
| 3 OpenSCAD enclosure | G3 | Not started |

Next: run the talk test of `nrf24_check` at the Blum (phone page, about 3 minutes). If the drive ignores a replayed close, pairing the board as a device of its own (Port-Net's route) comes after.

## Files

- `docs/plan.md` – recommended architecture, staged plan with go/no-go gates, bill of materials, safety measures, decisions D1–D10 and home checks. Published page: https://claude.ai/artifact/RrvkGMAwSHqTvnYmhZUmpy
- `research/README.md` – research index and condensed findings with status tags.
- `research/verification.md` – the 14 key claims with verdicts, corrected wording, evidence and sources; critic output; open questions.
- `research/raw/` – raw findings per research angle (evidence quotes, negative results, open questions) and the merged key claims.
- `research/ble_scan/` – the recording of the Bluetooth LE test at the cabinet (2026-11-24); `research/photos/` – the owner's photos of the switch board and the drive panel.
- `research/aventos-auto-close-plan.html` – standalone copy of the plan page.
- `docs/stage1-wiring.html` – schematic, perfboard layout, wiring table and build steps for the MuseLab nanoESP32-C6 and the nRF24L01 (pins: CE GPIO1, CSN GPIO7, SCK 10, MOSI 0, MISO 11).
- `firmware/nrf24_check/` – radio test with a phone page: the guided cabinet test (Blum channels 4, 10, 52; raw captures kept on flash; run on 2026-12-26) and the guided talk test (exact listening on Blum's addresses, acknowledgement check, replay of a recorded close after confirmation), plus module check, scan, watch, sniffer and the clone self-test. Tested on a computer against a simulated radio, and on the board at home.
- `firmware/ble_scan/` – ESP32-C6 sketch that listens for Bluetooth LE advertisements from the switch and drive (passive scan, no wiring). Runs without a computer: it records to its own flash and has a Wi-Fi page for a phone. Run at the cabinet on 2026-11-24: no Bluetooth LE advertising followed five switch presses (recording in `research/ble_scan/`); the drive in Link mode is not tested yet.

## Key facts in one breath

Blum's switch and drives talk Nordic Enhanced ShockBurst (nRF24L01+-compatible; the switch's own chip is an nRF52805) on 2404/2410/2452 MHz (the drive's FCC test report lists exactly these three), not Bluetooth; an open-source ESP32 + nRF24L01+ library can join the drive as a virtual synchronised drive and send an absolute close, but it is untested on the HF top generation; the switch itself only sends a toggle trigger; a push on the front opens the flap with no radio frame at all, so a reed sensor on the flap is the reliable trigger; no Blum drive has a wired input and Blum offers no timer.
