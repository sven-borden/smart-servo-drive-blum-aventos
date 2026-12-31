# Research outcome (phase 1), 2026-11-05

Question: how can an ESP32-class device notice that the Blum AVENTOS lift (SERVO-DRIVE) was opened and make it close five minutes later? The owner's lift is an **AVENTOS HF top**, i.e. the top-generation drive unit 23.A000 / 23.A001.

## Files

| File | What it is |
|---|---|
| `README.md` | This index plus the condensed findings. |
| `verification.md` / `verification.json` | The 14 key claims with the verifier's verdict, corrected wording, evidence and sources; completeness-critic output; merged open questions and questions for the owner. |
| `raw/research_*.json` | One file per research angle (product, regulatory, prior art, patents, behaviour, alternatives, platform, RF implementation): every finding with confidence, quoted evidence, source URLs, design impact, negative results, open questions. |
| `raw/merge-claims.json` | The merged key claims as handed to verification. |
| `raw/gapfill_*.json` | Targeted follow-ups requested by the completeness critic. Never arrived: not in the repository or its history (checked 2026-12-19). |
| `research-report.md` | Full synthesis with status tags and sources, meant to come from the background workflow. Never arrived (checked 2026-12-19). This README and `verification.md` are the record. |
| `aventos-auto-close-plan.html` | Standalone copy of the plan page published as an artifact (draft 1.1). Diagrams render via mermaid from a CDN. |
| `photos/` | The owner's photos of the switch PCB and the drive panel (2026-11-24). |
| `cabinet/` | Radio recordings from the three cabinet visits (2026-12-26, 27 and 28). They answer several of the open points below, see `../README.md`. |
| `ble_scan/` | Recordings from the `firmware/ble_scan` sketch: event log (`.log`) and device table (`.tab`) per run. Read in "Bluetooth LE scan at the cabinet" below. |

Plan derived from this research: `../docs/plan.md` and https://claude.ai/artifact/RrvkGMAwSHqTvnYmhZUmpy

## How it was produced

Multi-agent workflow: eight research agents (Opus, max effort), each with one angle, searching in EN/DE/FR/NL/IT and reading primary sources (Blum manuals and declarations of conformity, FCC/ISED records, patents, library source code, datasheets, forums). A merge agent distilled 14 design-relevant claims; one verifier per claim acted as skeptic and independent fact-checker; a completeness critic requested gap-fill research; a synthesis agent writes the full report. Downloaded sources were kept as local copies for the verifiers. Two agents were blocked by model safeguards on the first run and re-run with neutral wording; a usage limit interrupted the first verification pass. Status at the time of writing: 13 of 14 claims verified (C08, the "no rolling code / fixed IDs" claim, failed twice and is still unverified), critic done, gap-fill and synthesis pending. Checked 2026-12-19: the gap-fill files and the synthesis never arrived, and C08 is still unverified.

## Condensed findings

Status tags: [confirmed] primary source quoted and independently checked; [uncertain] plausible, not proven; [corrected] partly wrong in the first pass; [inferred] engineering inference.

### The owner's system
- AVENTOS HF top → SERVO-DRIVE drive unit 23.A000 (set with 1500 mm distribution cable, connecting node, end protectors) or 23.A001 (unit). FCC ID W95-23A001 (grants 2022-10-23: Part 15 Class B digital device + Part 15.249 transmitter, 2404–2452 MHz). EU since 2023, US 2024. Buttons: Link, Ok, Play ("test 2x"), Collision, Reset. [confirmed]
- Switch 23P5020 (round button, battery LED + Connect LED, FCC W95-23P502L00-01, CR2032, 10 mA rated); older 21P5020. Press-fit in a Ø35 mm bore on each carcass side. Up to 6 switches per drive, each switch bound to one drive. Linking: Link → press each switch → Ok. Synchronising two drives: Link on both → Ok → Play (reference run, max 3 drives). Collision avoidance links up to 6 drives. Reset restores factory settings. [confirmed; the "no limit documented for top" statement was corrected]
- Other families for reference: 21FA00x classic HF/HS/HL (buttons SWITCH/SYNC/COLL/Reset Motion/Reset Wireless), 23KA00x HK top. Drive label on the left lift mechanism: article number, BAU serial, FCC ID. Blum updated SERVO-DRIVE electronics in September 2025 (source: dealer/press mentions; no official change note found). [confirmed / uncertain for the 2025 change]

### Radio link
- All current radio parts share one spec: 2.404–2.452 GHz, max +4 dBm (2.5 mW), ~10 m, "bidirektional, über codierte Telegramme". EU DoCs cite EN 300 440 (generic SRD), never EN 300 328 or a sub-GHz standard. [confirmed]
- Protocol: Nordic Enhanced ShockBurst (nRF24L01+ link layer), GFSK 1 Mbps, no hopping; channel 4 (2404 MHz) operation, channel 10 (2410 MHz) sync discovery, 2452 MHz listed in an FCC record; 5-byte addresses 0xDD + reversed 3-byte device ID + pipe byte (01 switch pipe, 02 sync pipe); dynamic payloads; auto-ACK with ACK payloads; CRC-16. Confirmed at code level (Port-Net library) and independently by bluhm-de's write-up. RF chip in the switch read from the owner's photo (2026-11-24): Nordic nRF52805, see "Owner's hardware photos" below; the drive's chip is still unseen (FCC internal photos inaccessible). [confirmed]
- Not Bluetooth: no Blum document mentions it; the band does not cover 2402–2480 MHz; DoC under EN 300 440; the switch is filed as "2.4 GHz proprietary, GFSK". The only Bluetooth mention is a US retailer bullet. Measured on the owner's system on 2026-11-24: no Bluetooth LE advertising at five switch presses, see "Bluetooth LE scan at the cabinet" below. [confirmed]
- Switch frame: 9 bytes "ba MM NN ff 01 20 XX YY dd" to receiver address "dd NN MM ba 01": switch ID, one fixed command (0x20), a counter; no open/close field. The drive picks the direction. Counter reportedly not checked (no rolling code) on the generation analysed. [confirmed for the frame; the "not checked" part is claim C08, unverified]
- Blum patents: 2008 family (switch ID + function code, teach-in via a connect key; block diagram labels the radio "nRF"); 2009 family (radio on a separate SPI board); 2020 family (US12698670B2 etc.) names ShockBurst/ESB for the switch link and Bluetooth/Wi-Fi for phones and a bridge; some embodiments mention encryption and time windows. No patent gives bit-level formats. [confirmed]

### The open-source library (Port-Net/BlumServoDrive)
- ESP32 + nRF24L01+ via RF24; 15 commits 2024-12-27 to 2025-01-10, v0.3.0, 0 stars; LICENSE GPL-2.0 vs library.json LGPL-3.0. Pairs through the drive's sync discovery (channel 10, address "BLUMS"), learns the drive ID, then runs on channel 4. Sends absolute moves (0x25 wake, 0x26 move with byte 12 = 0x01/0x10), receives the drive's 0x25/0x26 frames as OPEN/CLOSE callbacks. Frame types 0x27 sync identify, 0x42 wireless reset; response = request | 0x80; 8-bit sequence counter never checked. [confirmed]
- Caveats: open/close byte mapping contradicts itself between send and receive; four bugs (assignment in a condition, unassigned `_pipe`, off-by-one bounds check, NVS namespace cleared); not thread-safe; no failure callback; retries 5 × 500 ms per frame type; pairing aborts after 20 s. Author's hardware undocumented; example pins match a Seeed XIAO ESP32-C6 exactly. Drive generation tested is unknown; naming matches the classic SYNC buttons. The top generation (the owner's) is untested. [confirmed]
- Whether a sync partner is notified of every movement, including front-press openings, is an untested assumption. [uncertain]

### Operational behaviour
- Normal opening is a brief push on the front (about 2 mm bumper travel); the switch "triggers opening or closing" and in practice toggles; the flap can be moved by hand at any time; none of these produce a switch frame except the switch press. [confirmed; corrected on 2026-12-27: a push on the front presses the switch, so it does send the switch's frame, see "Answered since" below]
- Collision detection stops opening and closing on contact, even right after a close command. Lean protection ignores presses held too long. After a mains cut the flap stays put and a switch press re-activates the drive. Duty S3 5 %, max 10 movements per 10 min. LEDs only, no beeper. No timer, auto-close, app or API exists (SERVO-DRIVE flex has a 2.5/4/8 s hold-open for appliance doors; "SERVO-DRIVE smart" is an unreleased concept). What a switch press during motion does is undocumented. [confirmed]

### Electrical and wired options
- No AVENTOS drive has a wired control input; the only cable is the two-core 24 V DC SELV distribution cable. Power supplies: Z10NE040 family 72 W/3 A, Z10NA40x 24 W/1 A plug-in (one drive), earlier Z10NE030 24 W, Z10NA300 12 W, US Z10NE020G 72 W. Blum forbids connecting other devices to its supply and recommends a switched outlet. [confirmed]
- Switch internals (daumemo teardown, HK top): PCB 23P502L00.01, test pads for +3 V, GND and the two button contacts (the pad names and the "maybe 1.8 V" rail are the blogger's annotations). Proven: 3.3 V feed plus a potential-free contact across the button pads for 0.8 s toggles the flap. Recommended actuator: PhotoMOS (e.g. AQY212EH) or opto, never a GPIO/MOSFET to ground. [uncertain for the pad details, confirmed for the method]

### Prior art
- daumemo.com (2026-02): modified 23P5020 + reed sensor + Fibaro Smart Implant (Z-Wave) on an HK top; 3D-printed housing (Thingiverse 7293224). bluhm-de.com (2023): protocol write-up, channels and addresses paywalled (€15), Arduino sketch €25. Shelly forum (2025-01): Shelly Plus Uni plan, not built. Older: Sonoff SV (HA forum 2019), Control4 forum (2024). Nothing in ESPHome, Home Assistant core, rtl_433, Flipper Zero, URH; no Reddit/Hackaday write-ups. [confirmed]

### RF implementation options
- ESP32 + genuine Nordic nRF24L01+ over SPI (clones Si24R1, BK2425/RFM7x, XN297 reportedly fail ACK-payload/dynamic-payload exchange). nRF52840 (XIAO nRF52840 with nrf_to_nrf, or Nordic ESB in nRF Connect SDK with legacy nRF24 config) is a single-chip alternative without Wi-Fi. XIAO ESP32-C3 needs a CSN pull-up or pin remap (MISO = GPIO9 strapping pin); XIAO ESP32-C6 matches the library's pins. Toolchain: arduino-esp32 3.x, RF24 1.4.10 for a faithful first test then 1.6.2 (IRQ masked by default since 1.6.0). ESPHome possible via an external component on an esp-idf nRF24 driver, not plug-and-play. [confirmed / uncertain for clone behaviour]
- Verification tools: RF24 scanner, a second nRF24 on the computed drive address, Nordic nRF52840 dongle in ESB monitor mode (~€12). An RTL-SDR cannot tune 2.4 GHz; a 2.4 GHz SDR with Universal Radio Hacker is optional. [confirmed]
- Legal: EU 10 mW e.i.r.p. (ERC/REC 70-03 band i, EN 300 440); US 47 CFR 15.249. Plain modules at low power are fine; PA+LNA modules would exceed limits at full power. Wi-Fi channel 1 overlaps 2404/2410 MHz. [confirmed / inferred]

### Non-RF building blocks
- Flap sensing: reed + magnet at the closing edge (works for HF/HS/HL/HK; actuates at 15–25 mm); ToF (VL53L0X) as a non-contact alternative; tilt/accelerometer fails on HL; current sensing gives motion but not position and modifies Blum cabling. Wire reed so a broken cable reads "not closed". [confirmed]
- Actuation: isolated contact (PhotoMOS/opto) across the button of a spare 23P5020; mechanical pusher as last resort. Firmware patterns in ESPHome or Arduino: closed → opened → wait → warn → close → confirm → retry once → fault; disable ESPHome's 15-min reboot-on-no-API for standalone use; boot-quiet outputs. [confirmed]
- Safety: keep Blum collision detection; warn 5 s audibly and visually before an unattended close (garage-door practice, 16 CFR 1211.14 pattern); presence veto (LD2410) optional; one retry then latch; respect the duty rating; IEC 60335-2-116:2025 covers motorised kitchen units; Blum's DoC for 23.A000/23.A001 cites EN 60335-1 and EN ISO 14118. [confirmed]

### Platform and enclosure
- Board: Seeed XIAO ESP32-C6 (~€8.50) recommended; XIAO ESP32-C3 (~€7.90), XIAO nRF52840 (~€11.90). Power: separate USB-C 5 V; if a 24 V source were ever used, MP1584 has little margin and Mini360 is out of spec. Battery only realistic for a deep-sleep, reed-woken, spare-switch variant; a continuous nRF24 receiver (13 mA) needs USB. [confirmed]
- Enclosure: YAPP_Box (MIT) parametric generator; BOSL2; NopSCADlib XIAO model (21 × 18 × 1.2 mm); PLA/PETG ~0.01 dB at 2.4 GHz; ≥ 15 mm antenna clearance from metal, ≥ 30 mm from the Blum PSU, cables clear of moving parts; M2 inserts 3.2 mm holes, M2.5 4.0 mm; VHB tape or screws. [confirmed]

### Owner's hardware photos (2026-11-24)
Files: `photos/switch-pcb-23P502L00.01.jpg`, `photos/drive-panel-link-ok-play.jpg`.
- Switch: PCB silkscreen `23P502L00.01`, revision `S1b` → SERVO-DRIVE switch 23P5020 (FCC ID W95-23P502L00-01). [confirmed]
- Switch RF chip: marking `N52805` / `CAAA…` / `2419…` → Nordic nRF52805 in the 2.48 × 2.46 mm WLCSP, date code read as week 19 of 2024. A crystal marked `32.0` (32 MHz, the nRF52 reference frequency; an nRF24L01+ uses 16 MHz) sits next to it. The chip footprint in the photo fits the WLCSP, not a 4–5 mm QFN. [confirmed for the nRF52 family; second and third marking lines are at the limit of the photo]
- What the chip means: the nRF52805 is a Bluetooth LE + 2.4 GHz proprietary SoC (1 and 2 Mbps, +4 dBm max, which equals Blum's stated maximum). There is no nRF24L01+ in the switch; nRF52 radios run Enhanced ShockBurst in firmware and are on-air compatible with nRF24L parts (Nordic ESB user guide). The photo is consistent with the documented ESB link and with the FCC description "2.4 GHz proprietary, GFSK", but the chip alone cannot show which protocol the firmware uses. [inferred]
- Drive: panel with Link / Ok / Play buttons and recessed collision / reset keys → top-generation SERVO-DRIVE unit (23.A000 / 23.A001 for HF top). The article number itself is on the label of the left lift mechanism, which the photo does not show; the sticker `AK-243/0` is a safety pictogram, not a model number. [confirmed for the generation]

### Bluetooth LE scan at the cabinet (2026-11-24)
Files: `ble_scan/2026-11-24-s001.log`, `ble_scan/2026-11-24-s001.tab`. Sketch: `../firmware/ble_scan`.
- Setup, as told by the owner: ESP32-C6 about 2 m from the switch with no wall between, powered from a phone's USB port. Five times: BOOT press (a `MARK` in the log, at 74.5, 110.6, 128.7, 145.2 and 162.7 s), then a press on the Blum switch; the flap moved every time. Wi-Fi on the board was off until 221.6 s, so listening was continuous during the presses. 286 s in total, 14 898 adverts from 41 devices, 0 dropped.
- Result: no Bluetooth LE advertising that follows the switch presses. [confirmed for legacy advertising at switch presses]
  - 37 of the 41 devices carry Apple's company ID (0x004C). No device carries Nordic's (0x0059).
  - All five `NEW` events are Apple devices changing their random address: each new address starts within 0.2 s of the moment an address with the same payload format stops (117.0, 117.0, 120.7, 120.7 and 144.2 s). The one that prints 1.0 s after mark 4 had started 1.0 s before that mark.
  - The other Apple addresses first heard after a mark are all at -89 dBm or weaker. Three came within 10 s of a mark (2.1 s after mark 2, 1.3 s and 7.0 s after mark 3) and then kept transmitting for 55 s or longer; the rest came 48 s or more after the last press. A switch 2 m away in free sight should be far stronger than -89 dBm and should transmit only around a press. [inferred]
  - The four non-Apple devices: a Logitech device (public address with Logitech's prefix, there from power-up), a Xiaomi-type plant sensor (service 0xFE95, product 0x0098, there from power-up), an Aranet4 CO2 sensor (company 0x0702 SAF Tehnika; the payload decodes as a valid Aranet4 reading; -87 dBm, first heard 11.7 s after mark 5), and one unidentified device with a Murata address prefix and a 128-bit service UUID that a web search did not find (-90 dBm, three adverts at 89.5 s, 15 s after mark 1 and never again). None follows the presses.
  - Every device received at -50 dBm or stronger is an Apple device that was there from power-up, presumably the phone powering the board and devices near it.
- Not covered: the drive in Link (pairing) mode; Bluetooth 5 extended advertising, which the scan does not receive; a clear hold of the board next to the drive (the owner thinks it was done after the last press but is not sure, and the log shows no device that appears or gets strong in that time other than Apple ones). The proprietary link itself is invisible to this scan in every case.
- What it means: on a switch press, neither the switch nor the drive advertises over Bluetooth LE. This agrees with the documented Enhanced ShockBurst link. The next radio step needs an nRF24L01+ module.

### Answered since, at the cabinet (2026-12-26 to 28)
- Pairing is not needed: the drive (23.A001) accepts the switch's recorded press again, 6 of 6 times over two days, so it does not check the counter strictly.
- The switch uses 2404 MHz (channel 4), and very likely 2452 MHz (channel 52) only when nobody answers there.
- The drive reports open (`03`) or closed (`01`) in its answer on pipe `02`.
- A push on the front makes the flap press the switch, so it sends the switch's message.

### Still unknown
- Does the top-generation drive accept the library's sync pairing, and does it relay front-press moves to a sync partner?
- Real meaning of byte 12 in 0x26 frames (0x01 vs 0x10).
- Which channel(s) the switch itself uses for commands and programming (bluhm-de paywalls them; 2452 MHz is a guess from the FCC record).
- What changed in the September 2025 electronics update; whether post-2025 drives check counters or encrypt.
- Exact RF chip in the drive (the switch's is an nRF52805, read from a 768 px photo; a sharper close-up would confirm the marking).
- Whether the drive advertises over Bluetooth LE in Link (pairing) mode. At switch presses neither part does (scan of 2026-11-24 above); Link mode was not tried.
- Behaviour of a switch press during motion; collision-detection force threshold.
