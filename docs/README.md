# Documentation

An ESP32-C6 board with a small radio module closes a kitchen flap that was left
open. The flap is a Blum AVENTOS HF top with SERVO-DRIVE, Blum's electric drive.
The board plays back a recorded press of the flap's own switch, over Blum's own
radio, and only after the drive has said that the flap is open. Nothing on the
Blum system is changed. A website adds settings, history and messages. It can
never move a flap.

Where the project stands is under [Status in the main README](../README.md#status).

## The parts

```mermaid
flowchart TB
  switch["Switch<br/>by Blum"]
  drive["Drive<br/>by Blum"]
  flap["Flap"]
  board["Board<br/>ESP32-C6 and radio module"]
  phone["Phone"]
  website["Website<br/>optional"]

  switch -- "press, by radio" --> drive
  switch -. "heard as well" .-> board
  drive -- "motor" --> flap
  board <-- "open or closed?" --> drive
  board == "recorded press" ==> drive
  board <-- "news and settings, every 30 s" --> website
  phone -- "the board's page, at home" --> board
  phone -- "settings, history" --> website
```

## One opening

| Time | What happens |
| --- | --- |
| 0:00 | Someone presses the switch or pushes the front. The drive opens the flap, and the board hears the same radio message. |
| 0:08 | The board asks the drive. It answers "open". From now on the board asks every minute. |
| 5:00 | The time is up. The drive still says "open", so the board's light blinks amber for 5 seconds. A tap on the board's button gives the flap the whole time again. |
| 5:05 | The board asks once more and gets "open". It sends the recorded press, once. The drive closes the flap. |
| 5:18 | The board asks what came of it. The drive says "closed". |

A press means "move", not "close": sent to a closed flap, it opens it. That is why
the board always asks first, and why it never sends the press twice to be safe.

## To learn more

GitHub shows the HTML pages below as source text. To read them, clone the
repository or download it (Code, Download ZIP), then open the file in a browser.
They work without a network; only the typefaces come from the internet.

| To learn | Open |
| --- | --- |
| 1. The whole system on one page: times, parts, what works when one is missing, safety, hardware | [how-it-works/index.html](how-it-works/index.html) |
| 2. What goes over the air, byte by byte, what is measured and what is not known | [how-it-works/radio.html](how-it-works/radio.html) |
| 3. When the board asks, warns, sends or gives up, and where that is in the code | [how-it-works/board.html](how-it-works/board.html) |
| 4. What the website adds, how it and the board agree, how to run it | [how-it-works/website.html](how-it-works/website.html) |
| 5. How to set it up in a kitchen and live with it | [setup.html](setup.html) |
| How to wire the radio module, and what to measure before the first power | [stage1-wiring.html](stage1-wiring.html) |

The commands are in the READMEs next to the code:
[firmware/autoclose](../firmware/autoclose/README.md),
[firmware/nrf24_check](../firmware/nrf24_check/README.md) (the radio test) and
[web](../web/README.md). The recordings from the cabinet are in
[research/cabinet](../research/cabinet), what others have published in
[research/README.md](../research/README.md).

## Kept as a record

These two describe an earlier moment. The plan says at its top what has changed since.

| File | What it is |
| --- | --- |
| [plan.md](plan.md) | The plan of 05.11.2026, before anything was built. Two routes, the risks, the sources. |
| [status.html](status.html) | The state of 27.12.2026, the day before the board's program and the website were written. Superseded. |

## Change this, then update that page

| Changed | Page |
| --- | --- |
| A time, limit or rule in `flap.h` | board: states, times, when something goes wrong. If the course of one opening changes: overview and this page. |
| Frames, addresses or channels in `blum.h`, or a new measurement | radio, and there also "What is not known" |
| The light, the button or a label on the board's page | board, setup |
| `loop()`, what is stored, the board's page, the USB commands | board |
| The message or the answer between board and website | website, and the contract in [firmware/autoclose/README.md](../firmware/autoclose/README.md) |
| A table, a page, the login or the deployment of the website | website, [web/README.md](../web/README.md) |
| Pins or parts | overview, wiring page |

Each page ends with the firmware version it describes and the files it was
written from. Raise both when you bring a page up to date.

There is nothing to build: edit the HTML directly, the drawings too, which are
inline SVG. The styles, the header and the links between the five pages are the
same in each file, so change them in all five. The part between `borden:start`
and `borden:end` comes from the brand's script: leave it as it is.
