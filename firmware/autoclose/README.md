# autoclose

Closes a Blum AVENTOS flap (SERVO-DRIVE) that was left open. The board asks the
drive by radio whether the flap is open, warns after 5 minutes, and sends one
recorded press of that flap's own switch.

It works on its own. Home Wi-Fi and the website ([`web/`](../../web)) are
optional: they add settings from anywhere and a history.

## What it does

1. The switch is pressed. The board hears it, waits 8 s for the flap to finish
   moving, and asks the drive. It also asks once a minute, so a press it did not
   hear costs at most a minute.
2. Open for 5 minutes: the light blinks amber for 5 s, and the buzzer sounds if
   it is switched on. The website can keep a flap open for an hour, and the buzzer
   silent at night.
3. The board asks once more. Only if the answer is "open" does it send the press.
4. After 12 s it asks what came of it.

The recorded press is a toggle: sent to a closed flap it would open it. So:

- nothing is sent without an "open" answer less than 1.5 s old, and the board
  listens to the switch for a quarter of a second between the answer and the
  press, in case someone was faster;
- the message that moves the flap is sent once. The radio chip's own
  retransmissions carry the same packet number, which the receiver counts as one;
- a press that was acknowledged but did not close the flap is not repeated:
  something is in the way. The light stays amber until someone presses the switch;
- a drive that stops answering, or answers neither open nor closed, is asked once
  a minute, and nothing is sent. The light stays amber and the page says why;
- a press that never reached the drive is tried again after a minute, with a new
  warning, three times at most;
- the board stays one move under Blum's limit of 10 in 10 minutes.

The drive's own collision detection stays in charge of the movement.

## Buttons and light

| Press BOOT, or the added button | |
| --- | --- |
| short | keep the flap open: the whole time starts again. Counts up to the last moment before the press goes out |
| 3 s | open the board's own Wi-Fi for 10 minutes |

| Light | |
| --- | --- |
| amber, fast | a flap closes in a moment |
| amber, steady | a flap did not close, or a drive does not answer: the page says which |
| blue, a blip every 5 s | a flap is open, the time runs |
| green, a blip every 5 s | all closed |
| white, slow | adding a flap: press its switch |
| red, slow | the radio module does not answer |
| dark | just started, the drives have not been asked yet |

## Added parts

Both are optional and go on the left header, next to each other.

| Part | From | To |
| --- | --- | --- |
| Passive piezo buzzer, 3 V | GPIO 18 | GND |
| Push button, normally open | GPIO 19 | GND |

No resistor is needed: the button uses the chip's own pull-up, and a passive
piezo draws a few milliamperes. An active buzzer (one that beeps on plain
voltage) or a magnetic one is not the right part. The buzzer is off until it is
switched on in the settings.

## The board's page

- Without a home network: join the Wi-Fi `blum-autoclose`, password `blumradio`,
  and open `http://192.168.4.1`.
- On the home network: `http://flaps.local`.

It shows each flap, changes the settings, adds a flap, and joins the home Wi-Fi
and the website. Anyone on the same network can open it; it has no password of
its own. It answers only to its address and to the names a home network gives it
(`flaps`, `flaps.local`, `flaps.home` and the like), so that another website
cannot reach it through a browser.

"Watch for 30 s", under "More", asks the drive about three times a second and
shows each new position byte with its time. It is there for the cabinet: move the
flap meanwhile, by its switch and by hand, and stop it halfway.

Set the router's 2.4 GHz channel to 6 or 13 if you can. Blum's radio uses 2404
and 2452 MHz, which Wi-Fi channels 1 and 7 to 11 overlap. The page says which
channel the router is on.

## Adding a flap

1. On the board's page, choose "Add a flap". The light blinks white.
2. Press the new flap's switch, and again once the flap has stopped, until the
   page says it was heard.
3. Press it once more. The board records that press, asks the drive for the
   position, and saves the flap.

Each flap needs its own recording, because each drive has its own address. The
switches of the first two flaps are listened to all the time, which is as many
as the chip can tell apart by whole address. A third to sixth flap is found open
by the question every minute, so it may close up to a minute later than set; its
switch is listened to while its warning runs and while it closes.

## Files

| File | |
| --- | --- |
| `flap.h` | the rules: when to ask, warn, send, stop |
| `blum.h` | the addresses, frames and answers, as measured |
| `autoclose.ino` | radio, settings, light and buttons, Wi-Fi, website |
| `page.h` | the board's page |
| `roots.h` | the root certificates of Let's Encrypt and ZeroSSL, one of which must have signed the website's |
| `esb.h` | the frame decoder, a copy of `../nrf24_check/esb.h` |

`test/run.sh` runs the rules and then the whole sketch against simulated flaps on
a computer: 41 situations, among them a lost acknowledgement, an obstacle, a
drive out of reach, a tap at the last moment, a power cut and a website that is
down.

## Building

```
arduino-cli core install esp32:esp32
arduino-cli lib install RF24
arduino-cli compile --upload -p PORT firmware/autoclose
```

The board options are in `sketch.yaml`. Use the USB port marked ESP32C6.

## The website's contract

Every 30 s, or 2 s after something happened, the board sends
`POST /api/device/sync` with `Authorization: Bearer KEY` and a JSON body: its
settings, the state of each flap, and the events since the last exchange. Times
are ages in seconds, because the board has no clock.

The answer is plain text, one item per line:

```
flaps 1
rev 12
ack 345
set buzzer 1
set warn 5
flap 51A7F3 auto 1
flap 51A7F3 delay 300
flap 51A7F3 name Glasses
set quiet 28800
flap 51A7F3 hold 3540
end
```

`rev` is the number of the website's settings. The board takes them when the
number is not the one it has, unless something was changed on the board since
(`dirty` 1): then the website takes the board's. `boot` and `edit` say which
change that was, so a message repeated because its answer got lost does not undo
what was changed on the website meanwhile. `ack` is the last event stored.
There is no line that moves a flap: the website cannot do that.

`quiet` and `hold` are no settings but countdowns, in seconds, and are taken from
every answer whatever `rev` says. `quiet` (0 to 86400): the buzzer makes no sound,
the light warns as usual. `hold` (0 to 14400): the flap is not closed by itself,
also if it is closed and opened again meanwhile; "Close now" on the board's page
still works. When it ends, the whole time counts again. 0 ends either at once, a
missing line changes nothing. The board counts them down by itself, so they end
without the website too; they are not kept through a restart, and the website's
next answer brings them back. The board tells what is left under the same names.

## Not known yet

- What the drive answers while the flap moves or stands halfway. Any value other
  than open or closed is logged as `odd` and never leads to a press. But if it
  says "open" until a flap has closed, then a flap that someone closes by hand
  during the warning gets the board's press too, and opens again. "Watch for 30 s"
  at the cabinet will tell.
- Whether asking every minute for weeks bothers the drive.
- How often a press is lost over a day at the board's final place.

The log (`/log` on the board's page) and the history on the website will tell.
