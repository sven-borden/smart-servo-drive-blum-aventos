# smart-servo-drive-blum-aventos

Auto-close add-on for a Blum AVENTOS HF top lift with SERVO-DRIVE: an ESP32 board that notices when a flap has been opened and closes it five minutes later, over Blum's own radio link. With a website for the settings. An own circuit board, made by JLCPCB, comes next.

**How it works: [docs/README.md](docs/README.md).** One opening step by step, the radio link byte by byte, the board's rules, the website, and a setup guide.

## Status

Last change: 2026-12-28.

**The board closes real flaps.** Since the evening of 2026-12-28 it is at the cabinets with three flaps, two of them added on site by two presses of their switch. In the first hour it closed them 8 times out of 8, each at the first press; one close came after the full five minutes, and the history does not tell which of the others were "Close now". It stays there for some days of trial.

What the repeat test showed at the cabinet on 2026-12-28 (`research/cabinet/2026-12-28-r016.log`):

- The recorded press moved the flap 5 times out of 5, at low power, acknowledged on channel 4 at the first try, although the switch's own counter was far ahead by then.
- It is a toggle: the same message opened a closed flap. So the board must know the position before it sends.
- The drive tells its position by radio: a one-byte question to `DD 51 A7 F3 02` brings back `F3 A7 51 B0 02 xx PP`, with `PP` = `03` open or `01` closed, 10 readings out of 10. **No reed sensor is needed.**
- Channel 4 heard every press, 5 of 5 here and 9 of 9 with those of the day before. **One radio module is enough.** (At the cabinets it was less even: 2 of 6 openings of a flap the board listens to came without a press it heard. The question every minute found both. The cause was very likely the board's own set-up of the chip, put right in 1.3.1.)

| Stage | Gate | State |
|---|---|---|
| 0 Identify and observe | G0 | Done as far as the build needs it. |
| 1 Radio feasibility spike | G1 | **Passed** on 2026-12-28, by replaying the switch's own message. Pairing is not needed. |
| 2 Device build and soak | G2 | **Built, being tried.** Firmware with timer, light warning, optional button, up to six flaps, up to four home networks: 46 of 46 simulated situations pass. At the cabinets since 2026-12-28 with version 1.3.0: three flaps, 39 of 39 left open were closed by 2026-12-30, all three from the board's final place, two of them at the second try. Version 1.3.1 also hears the first flap's switch when a second one is listened to, and keeps the two switches of a flap apart; it is not on the board yet. Open: what the drive answers while a flap is moved by hand, a week of logged use. |
| 2b Website | | **Built**, for https://flaps.borden.ch (`web/`): the kitchen, settings, messages to the phones, history. 50 of 50 tests pass, including the real firmware talking to it. An audit of its pages on 2026-12-30 gave 28 findings; 27 are fixed and online. It has recorded the board's first evening at the cabinets. Not tried: a message on a real phone. |
| 3 Own circuit board | | Circuit and board v1.0 are drawn, in [pull request 7](https://github.com/sven-borden/smart-servo-drive-blum-aventos/pull/7). To be made by JLCPCB, never built yet. |
| 4 Enclosure | G3 | On hold (2026-12-28): it follows the shape of the circuit board. |

Not tried yet: a flap that is moving, stopped halfway or moved by hand while the board asks; asking every minute for days.

## Files

- `docs/README.md` – the documentation: how the system works, in five pages, and a setup guide. The files below are the sources and the records.
- `docs/plan.md` – recommended architecture, staged plan with go/no-go gates, bill of materials, safety measures, decisions D1–D10 and home checks. Published page: https://claude.ai/artifact/RrvkGMAwSHqTvnYmhZUmpy
- `research/README.md` – research index and condensed findings with status tags.
- `research/verification.md` – the 14 key claims with verdicts, corrected wording, evidence and sources; critic output; open questions.
- `research/raw/` – raw findings per research angle (evidence quotes, negative results, open questions) and the merged key claims.
- `research/ble_scan/` – the recording of the Bluetooth LE test at the cabinet (2026-11-24); `research/photos/` – the owner's photos of the switch in the cabinet, its circuit board and the drive panel.
- `research/aventos-auto-close-plan.html` – standalone copy of the plan page.
- `firmware/autoclose/` – the device: watches the flaps, warns, closes them, and serves its own page on the phone. Its README has the rules, the lights, the wiring of the button, how to add a flap and what the website and the board tell each other.
- `web/` – the website (Astro, Postgres), made for Coolify. The board works without it.
- `research/cabinet/` – the recordings from the three cabinet visits: `2026-12-26-r007.log` and `c007.bin` (cabinet test, 7 frames heard), `2026-12-27-r012.log` and `c012.bin` (talk test, the replay closed the flap), `2026-12-28-r016.log` and `c016.bin` (repeat test, 5 of 5 replays moved the flap and the drive told its position). The `.log` files are the full on-board text; the `.bin` files are the raw radio captures as hex, one per line, decodable with `firmware/nrf24_check/esb.h`.
- `docs/status.html` – the status page of 2026-12-27, before the repeat test. Superseded by `docs/how-it-works/`.
- `docs/stage1-wiring.html` – schematic, perfboard layout, wiring table and build steps for the MuseLab nanoESP32-C6 and the nRF24L01 (pins: CE GPIO1, CSN GPIO7, SCK 10, MOSI 0, MISO 11).
- `firmware/nrf24_check/` – radio test with a phone page: the guided cabinet test (Blum channels 4, 10, 52; raw captures kept on flash; run on 2026-12-26) and the guided talk test (exact listening on Blum's addresses, acknowledgement check, replay of a recorded close after confirmation), plus module check, scan, watch, sniffer and the clone self-test. Tested on a computer against a simulated radio, and on the board at home.
- `firmware/ble_scan/` – ESP32-C6 sketch that listens for Bluetooth LE advertisements from the switch and drive (passive scan, no wiring). Runs without a computer: it records to its own flash and has a Wi-Fi page for a phone. Run at the cabinet on 2026-11-24: no Bluetooth LE advertising followed five switch presses (recording in `research/ble_scan/`); the drive in Link mode is not tested yet.

## Key facts in one breath

Blum's switch and drives talk Nordic Enhanced ShockBurst (nRF24L01+-compatible; the switch's own chip is an nRF52805) on 2404/2410/2452 MHz (the drive's FCC test report lists exactly these three), not Bluetooth; the switch only sends a toggle, and a push on the front sends the same message because the flap presses the switch; the drive accepts a recorded press again and again, and tells whether the flap is open or closed when asked, so the board needs neither pairing nor a sensor on the flap; each flap has its own drive address and needs its own recorded press; Blum allows 10 moves in 10 minutes, no Blum drive has a wired input and Blum offers no timer.
