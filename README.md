# smart-servo-drive-blum-aventos

Auto-close add-on for a Blum AVENTOS HF top lift with SERVO-DRIVE: an ESP32 device that notices when the flap has been opened and sends the drive a close command five minutes later. Later: a 3D-printed OpenSCAD enclosure.

## Status

Last change: 2026-12-26. The same status as a page: https://claude.ai/artifact/Wm9CvWSQ2THb4oX3YC8GJZ (private page, owner only).

The hardware is identified, and how its parts talk is known from documents and source code. A test at the cabinet showed no Bluetooth LE advertising at switch presses. Nothing has been heard or sent on Blum's own radio link yet. nRF24L01 modules were bought on 2026-12-19 (HORNAXYS, AliExpress, very likely clones). The perfboard is soldered and the module answers; a guided cabinet test (`firmware/nrf24_check`) is ready to run at the Blum, which is not at the owner's computer. The plan (draft 1.1, 2026-11-05) still waits for the owner's decisions D1–D10; the board question (D4) is settled in practice by the ESP32-C6 dev board on hand.

| Stage | Gate | State |
|---|---|---|
| 0 Identify and observe | G0 | Partly done. Known: lift type, drive generation, switch part number, switch radio chip. Open: drive label photo, three of the four quick tests, reed placement, power supply label, decisions. |
| 1 Radio feasibility spike | G1 | Perfboard built, module answers, listening mode works on this clone (`docs/stage1-wiring.html`, `firmware/nrf24_check/`). Done early: the Bluetooth LE scan at switch presses. Not done: the cabinet test (hear a Blum frame), pairing with the drive, the BLE scan with the drive in Link mode. |
| 2 Device build and soak | G2 | Not started |
| 3 OpenSCAD enclosure | G3 | Not started |

Next: run the cabinet test of `nrf24_check` at the Blum (phone page, about 4 minutes), then write the pairing test with the Port-Net library.

## Files

- `docs/plan.md` – recommended architecture, staged plan with go/no-go gates, bill of materials, safety measures, decisions D1–D10 and home checks. Published page: https://claude.ai/artifact/RrvkGMAwSHqTvnYmhZUmpy
- `research/README.md` – research index and condensed findings with status tags.
- `research/verification.md` – the 14 key claims with verdicts, corrected wording, evidence and sources; critic output; open questions.
- `research/raw/` – raw findings per research angle (evidence quotes, negative results, open questions) and the merged key claims.
- `research/ble_scan/` – the recording of the Bluetooth LE test at the cabinet (2026-11-24); `research/photos/` – the owner's photos of the switch board and the drive panel.
- `research/aventos-auto-close-plan.html` – standalone copy of the plan page.
- `docs/stage1-wiring.html` – schematic, perfboard layout, wiring table and build steps for the MuseLab nanoESP32-C6 and the nRF24L01 (pins: CE GPIO1, CSN GPIO7, SCK 10, MOSI 0, MISO 11).
- `firmware/nrf24_check/` – radio test with a phone page: the guided cabinet test (Blum channels 4, 10, 52; raw captures kept on flash), plus module check, scan, watch, sniffer and the clone self-test. Tested on a computer against a simulated radio; earlier version run on the board.
- `firmware/ble_scan/` – ESP32-C6 sketch that listens for Bluetooth LE advertisements from the switch and drive (passive scan, no wiring). Runs without a computer: it records to its own flash and has a Wi-Fi page for a phone. Run at the cabinet on 2026-11-24: no Bluetooth LE advertising followed five switch presses (recording in `research/ble_scan/`); the drive in Link mode is not tested yet.

## Key facts in one breath

Blum's switch and drives talk Nordic Enhanced ShockBurst (nRF24L01+-compatible; the switch's own chip is an nRF52805) on 2404/2410/2452 MHz (the drive's FCC test report lists exactly these three), not Bluetooth; an open-source ESP32 + nRF24L01+ library can join the drive as a virtual synchronised drive and send an absolute close, but it is untested on the HF top generation; the switch itself only sends a toggle trigger; a push on the front opens the flap with no radio frame at all, so a reed sensor on the flap is the reliable trigger; no Blum drive has a wired input and Blum offers no timer.
