# nrf24_check: does the nRF24L01 work, does it hear Blum, can it talk to it?

Stage 1 radio test. It runs on the MuseLab nanoESP32-C6 with the nRF24L01 wired as in `docs/stage1-wiring.html`: CE GPIO1, CSN GPIO7, SCK GPIO10, MOSI GPIO0, MISO GPIO11, all on the board's right header. An optional second module for `self`: CE GPIO22, CSN GPIO23, same SPI wires. Plug USB into the port marked ESP32C6, not CH343.

It runs three guided tests at the Blum cabinet, driven from a phone, that record enough to tell afterwards what happened, without going back:

- the **cabinet test** (about 5 minutes, listening only): does it hear Blum at all? Done on 26.12.2026: yes.
- the **talk test** (about 3 minutes): listens to Blum's own addresses, asks the drive for acknowledgements, then replays the switch's "close" once you confirm. Done on 27.12.2026: the replayed message closed the flap.
- the **repeat test** (about 4 minutes): sends that same message several times with real presses in between, once on a closed flap, and checks which presses the board hears.

And **Count presses**, which only listens, for hours, and counts the presses heard and missed.

## Status (2026-12-27)

| What | How it was checked |
|---|---|
| ESB frame decoder (`esb.h`) and test bookkeeping (`cabinet.h`) | `test/run.sh`: CRC check value, every bit offset, the pipe 1 path, 0 false Blum frames in 200 000 random captures |
| Talk test decoder and replay choice (`talk.h`) | `test/run.sh`: the frames recorded on 26.12.2026 decode whole at 18 bytes and are cut at 17; one wrong bit fails the CRC; which recorded frames a replay sends |
| Whole sketch, ten cabinet situations | `test/run.sh` runs the sketch against a simulated radio: no Blum; bursty background from other devices (must not count as Blum); Blum on ch 4 at 1 Mbps; Blum on ch 52 at 2 Mbps; a signal the decoder cannot read; no module; a clone that refuses the 2-byte address; a module that drops out mid-test; a drive that transmits on a push; manual commands. Each gives the expected verdict |
| Whole sketch, eleven talk situations and two `txtest` ones | Blum's switch as recorded (frames and the drive's acknowledgements, channels 4 and 52) against a drive that: acknowledges and obeys a replay; acknowledges but ignores it (rolling code); never acknowledges (clone fault) but obeys; with no switch heard; with no confirmation; with steps skipped; with a confirmation typed too early; with BOOT held across the question; with a module that restarts mid-probe; with a module that restarts on the first frame after Send close (the check frame takes it, the close still goes once); with no module. Nothing that can move the flap is ever sent before the confirmation. `txtest` with one restart and one frame never sent: both counted and named. `txtest` with flags lost as on the board: the old way fails with the same register readings as r010 (STATUS 0E, FIFO_STATUS 01, OBSERVE_TX 25), the current way loses none |
| Whole sketch, ten repeat situations and one counting | A simulated drive with a flap, listening on channels 4 and 52 by turns: it toggles; only closes; refuses the same message twice running; refuses old messages; never acknowledges; one press the board cannot hear, or none; an acknowledgement lost, so that the message arrives twice; no confirmation; a module restart. Never more than 10 flap moves (12 with the message arriving twice), nothing that can move the flap sent before a tap. `count`: six presses, one on channel 52 only, gives 5 heard and 1 missed |
| Arduino build | `test/prototypes.sh` (run by `run.sh`) finds a type defined in the `.ino` below its first function and used in a signature, which arduino-cli rejects and the computer-side build does not. befb1c9 compiled on the Mac with no warnings (55 % of flash, 19 % of RAM) |
| Phone page | Checked in a browser against a stand-in server: step card, countdown, full-screen prompt, summary; no script errors |
| Earlier version on the board | 2026-12-26, ffb21f8: module A answers; Wi-Fi page works on the owner's phone; `watch` quiet with no Blum near; `sniff` on ch 4 gets 374 raw captures in 8 s, so this clone accepts the 2-byte listening address |
| Cabinet test at the cabinet | 26.12.2026 (r007): 7 Blum frames, all to `DD 51 A7 F3 01`, channels 4 and 52, 1 Mbps |
| Talk test at the cabinet | 27.12.2026 (r012): the drive acknowledges this module on `DD 51 A7 F3 01` and `02`; the flap closed on the replayed close |
| Talk test on the board | 26.12.2026 at home without Blum, befb1c9 then af13a2d: runs end to end, hears nothing, no acknowledgement, replay skipped (as expected without Blum). Sends ran into the deadline (6 of about 240, then 55 of 1920 with `txtest`); the register readings pointed to the way the board waited for a send's end, fixed since. With the fix (c19b5fc): `txtest` 0 of 1440 frames failed the current way (the old way, run beside it, 9 of 480); the talk test ran with no module fault, all 20 probes complete. Acknowledgements and the replay can only be tested at the cabinet |

## Build

Arduino IDE or arduino-cli with the esp32 core 3.x and the RF24 library by TMRh20 (1.5.0 or newer, for `update()` and `clearStatusFlags()`; written against 1.6.2). `sketch.yaml` selects USB CDC on boot and the no-OTA partition table, which leaves about 1.9 MB of flash for recordings.

```
arduino-cli lib install RF24
arduino-cli compile firmware/nrf24_check
arduino-cli upload -p <port> firmware/nrf24_check
arduino-cli monitor -p <port> -c baudrate=115200
firmware/nrf24_check/test/run.sh        # computer-side tests, about 2 minutes
```

## The repeat test

About 4 minutes, at most 10 flap moves (Blum's limit for 10 minutes).

### At the cabinet

1. Close the flap. If it has just moved a lot, leave it alone for 10 minutes. Board within 1 m of the drive, antenna in the open.
2. Join `blum-radio` on the phone, open `http://192.168.4.1`, set auto-lock to 5 minutes or more.
3. Tap **Start repeat test** (or hold BOOT for 2 s). Press the switch only when the screen says so.
4. Before each send the board asks. Check that the flap is where the screen says (open, or **closed** in round 3) and that nothing is in its way, then tap. Afterwards say whether it moved.
5. Screenshot the summary; send it with `rNNN.log` and `cNNN.bin`.
6. Then, if the board can stay there on a charger: tap **Count presses** and use the flap as usual for some hours. Tap **Stop** at the end and send the log.

### The rounds

| Round | You do | The board sends | What it finds out |
|---|---|---|---|
| 1, 2, 4 | Open with the switch | The close of 27.12.2026, flap open | Whether one recorded message keeps working after more real presses |
| 3 | Open, then close with the switch | The same message, flap **closed** | Whether it opens the flap (a toggle) |
| 3, only if it opened | Nothing | The same message again | Whether the drive accepts the same message twice running |

If the drive acknowledges the message of 27.12.2026 but does not act on it, the later rounds send the newest press heard in this test instead.

### What else it measures

- **Missed presses.** The board stays on channel 4. On 27.12.2026 channel 4 had both frames of all 4 presses made while the board listened there, channel 52 had 4 of 8 frames; the drive's acknowledgement was there for half of the frames on channel 4 and for every one on channel 52. That fits a switch that tries channel 4 first and goes to 52 only when channel 4 gave no acknowledgement. If so, one module on channel 4 hears every press. Byte 11 of the switch's 14-byte frame goes up by one per press, so its jumps show the presses nobody heard.
- **Flap position.** Before and after each send, two one-byte frames ask the drive on `DD 51 A7 F3 02`. Its acknowledgement carries data (`F3 A7 51 B0 02 87 01` with the flap closed, 27.12.2026). The summary says whether one byte follows the flap.
- **How it sends.** Each frame goes again, cycling over channels 4, 52 and 10, until acknowledged or 250 ms have passed, if the drive has just acknowledged a question; else once, on channel 4 only. If an acknowledgement gets lost, the message can arrive twice and move the flap there and back: tap **It moved and came back**, and the summary leaves that round out.

The switch's 14-byte frame, as far as decoded: bytes 0-2 its number, 3 the type, 5 changes at every frame, 7-8 probably the time held in ms, 9-10 probably the battery in mV (low byte first), 11 the press counter, 12 always `10`.

## The talk test

The cabinet test (26.12.2026) heard the switch: 7 frames, all to `DD 51 A7 F3 01`, on channels 4 and 52 at 1 Mbps. The talk test is the next step: can this board talk to the drive? About 3 minutes, 8 flap moves.

### At the cabinet

1. Close the flap. Board within 1 m of the drive, antenna in the open. Switch at hand.
2. Join `blum-radio` on the phone, open `http://192.168.4.1`, set auto-lock to 5 minutes or more.
3. Tap **Start talk test**. Follow the card, as in the cabinet test.
4. In the last step the board asks before it sends anything that can move the flap: tap **Send close** only if the flap is open and nothing is in its way. A short press on BOOT that starts while the board asks does the same. No answer in 90 s: nothing is sent.
5. Screenshot the summary; send it with `rNNN.log` and `cNNN.bin`.

### The steps

| Step | Time | You do | What it finds out |
|---|---|---|---|
| 1 Check | 3 s | Nothing | As in the cabinet test |
| 2 Channel 4 | 34 s | Open, then close with the switch | Every frame and every acknowledgement on Blum's addresses, whole and CRC-checked |
| 3 Channel 52 | 34 s | Open, then close | The same on channel 52 |
| 4 Front push | 34 s | Push the front, then close with the switch | Whether anything is sent on Blum's addresses after a push |
| 5 Acknowledgements | 12 s | Nothing, keep clear | Whether the drive acknowledges this module: one-byte frames (no Blum command) to five addresses, 4 rounds, low and high power |
| 6 Replay "close" | about 40 s | Open with the switch, then tap Send close, then say whether the flap closed | Whether the drive acts on a recorded close press |
| Summary | | Read | One line per question |

### How it listens and sends

- **Exact listening.** The chip matches whole 5-byte addresses: pipes 1-5 are `DD 51 A7 F3` + `01`, `02`, `00`, `03`, `04`, pipe 0 one more address per step (`DD 92 DC F4 01`, `DD 48 0B FC 01` or `02`). Its own CRC and auto-acknowledge are off, so the board never answers anything; the CRC-16 is checked in software. Each capture is 18 bytes: enough for the switch's 14-byte frame, and short enough that the chip listens again before the drive's acknowledgement, 130 µs after each frame.
- **Acknowledgement check.** Sent the way Blum's devices send: dynamic payload length, CRC-16, auto-acknowledge with 5 retransmissions 1.25 ms apart. Each frame goes again, cycling channels 4, 52 and 10, until acknowledged or 120 ms have passed. The addresses after the first are guesses from Port-Net's address scheme (`DD` + an ID lowest byte first + a pipe number).
- **Replay.** The newest close press recorded whole: its 7-byte frame, then after the gap the switch left (20-200 ms) its 14-byte frame. Each frame is handed to the chip once per channel at most, the recorded channel first; other channels only if the drive acknowledged step 5 and this frame got no acknowledgement. A frame the chip hands over again would be a new message to the drive.
- **A module that stops mid-send** (a supply dip at full power) cannot hang the board: sends have their own 25 ms deadline instead of RF24's `write()`, which in RF24 1.6.2 can wait forever. At each such fault the board reads all the module's registers and names the cause: a restart (registers back to factory values: the supply dropped), no answer (every register FF: a wire), a frame never sent although the module was ready (the CE wire), or a send that finished late (the board was busy). The summary counts them by cause.
- **Waiting for the end of a send.** The board reads the status with a NOP while it waits and clears the flags only once one shows. Up to af13a2d it used RF24's `whatHappened()`, which clears the flags at every look: a flag raised between the chip handing out the status byte and the clear was lost. A lost "no acknowledgement" flag left the frame queued with CE high, so the chip sent it all over again until the 25 ms deadline. On the board (26.12.2026, r009 and r010) that was 6 of about 240, then 55 of 1920 frames, every one with the module's settings intact, 5 retransmissions done and 2 or 3 lost packets counted: not the wiring, not the supply. `txtest` runs the old way first, for comparison.
- **Check frame.** Before the probe of each address and before the replay, one frame goes to `E7 E7 E7 E7 E7`, an address no Blum device listens to, and the real address is set only once that frame went through (up to 3 fresh starts). A restart or a dead module shows on that frame, never on the recorded close. A probe address that fails mid-send gets one more go.
- **Not known yet**: whether byte 5 of the switch's frames (it changes at every frame) is a rolling code. Step 6 answers that for this drive.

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

No phone? Type `test` in the serial monitor and follow the LED. (Holding BOOT for 2 s starts the repeat test.)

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
- `cNNN.bin`: the raw captures of the radio (40 bytes each: time, channel, data rate, pipe, detector, step, 32 raw bytes; steps 11-16 are the talk test and 21-25 the repeat test, whose exact captures show as pipe `x0`-`x5` with the 18 bytes after the address), from 1 s before to 6 s after each prompt and for the first 10 s of the quiet step. The rest is mostly noise (the listening mode catches about 240 a second) and would fill the flash. It downloads from the page as hex text. If Blum turns out to use a frame format the decoder does not expect, these captures can be decoded again on a computer.
- Both survive a power cut; one pair per power-up; about 1.9 MB of flash in all (the page shows what is left; **Delete all recordings** frees it). A test needs about 1 MB for its raw captures: at its start the board deletes older `cNNN.bin` files, oldest first, until there is room. Text logs are kept.

### How the summary decides

- **Frames.** A frame with an address starting with `DD` is Blum. Any other address counts only once it has come back after two different presses: random noise makes one CRC-valid frame about every 10 000 captures (`test/test.cpp`). Addresses made only of `00`, `FF`, `55` and `AA` are what noise looks like to this receiver and never count.
- **Power detector.** It flags a 250 ms window as busy when its count is above what 95 % of the windows away from the prompts reach. A press counts as a signal when at least 4 of the 28 windows around it are busy and that many would happen by chance less than once in 1000. The summary believes the detector on a channel only if it saw at least two presses there and most of them. One busy moment proves nothing in this band: the first run at home (2026-12-26) had single bursts of 30 to 80 events from other devices, which the earlier test took for Blum.

### LED

| LED | Meaning |
|---|---|
| Green, steady | Press the switch now (blinking: in a moment) |
| Yellow, steady | Push the front now (blinking: in a moment) |
| White, slow blinking | Talk or repeat test: waiting for your tap |
| Green blip every 2 s | Idle, module answers |
| Red blinking | Module A does not answer |
| Blue blinking | Listening (sniff, exact) or watching |
| Cyan | Scanning |
| White flash | A frame (sniff) or a signal (watch) |
| Purple flash | Mark |

## Commands

From the page (Manual tools), or typed in the serial monitor at 115200 baud.

| Command | What it does | Sends? |
|---|---|---|
| `repeat` | The repeat test. Holding BOOT for 2 s does the same; holding it again stops it. | Yes: one-byte frames to the drive; the recorded close, each time only after `confirm` |
| `count`, `count 52` | Counts the switch's presses on channel 4 (or another) until `stop`: heard, and missed by the switch's own counter. One report an hour in the log. | No |
| `talk` | The talk test. | Yes: one-byte frames to the drive in step 5; the recorded close in step 6, only after `confirm` |
| `confirm` | In the talk and repeat tests, while the board asks: send the recorded close. The page's Send close button, or a short BOOT press begun while it asks. | Yes |
| `test` | The cabinet test. | No |
| `skip` | Ends the current step of the test and goes on. Skipping the replay step sends nothing. | No |
| `i` | Asks both modules for their registers. Runs at start-up too. | No |
| `scan` | Carrier detect over channels 0–125, 100 sweeps, about 11 s. | No |
| `watch` | Learns the background for 5 s, then hops over channels 4, 10, 52 and prints a line for each burst above it. Catches long transmissions; single short frames only sometimes. | No |
| `sniff` | Listens on channel 4 and prints every frame with a valid CRC whose address starts with `DD`. | No |
| `sniff 52`, `sniff all`, `sniff all 2m` | Another channel; hopping over 4, 10 and 52; at 2 Mbps. | No |
| `txtest`, `txtest nowifi` | About 12 s: 960 one-byte frames to `E7 E7 E7 E7 E7` (no Blum device listens there) on channels 4, 52 and 10, in groups of 12, four ways: the old way of waiting for a send's end (flags cleared at every look), then the current way with a fresh start before each group at low power, at high power, and with no restart. Counts the sends that do not finish, first frame after a start and later ones apart, and names each cause. `nowifi` switches Wi-Fi off meanwhile. | Yes, to an address no Blum device uses |
| `exact`, `exact 52` | Listens to Blum's own addresses only (`DD 51 A7 F3` + `01`/`02`/`00`/`03`/`04`, and `DD 92 DC F4 01`) on channel 4 or another, and prints each frame whole. Never answers. | No |
| `stop` | Ends the test, scan, watch, sniff or exact listening. Enter alone does the same. | No |
| `any` | Manual sniff also prints frames with other addresses. | No |
| `self` | Needs a second module (CE GPIO22, CSN GPIO23). Each module in turn sends 8 test packets on channel 80 (2480 MHz) at the lowest power; the other reads the NO_ACK bit as it was on air. | Yes, ch 80 |
| `m <note>` | Puts a mark in the log. A short press on BOOT too (except while the talk test asks for Send close). | No |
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
