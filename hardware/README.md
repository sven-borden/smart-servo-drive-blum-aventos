# Circuit board

The board that replaces the perfboard prototype: ESP32-C6, a soldered nRF24L01P module, 8 holes for a module of your own, USB-C, RGB light, buzzer, three buttons. KiCad 9, made for JLCPCB (2 layers, parts on the front only).

**Status, 28.12.2026: circuit and board (v1.0) are drawn and checked. Nothing has been ordered.** KiCad's board check with JLCPCB's limits, board against circuit: 0 errors, 0 warnings. Never built yet.

| File | What it is |
| --- | --- |
| `flaps.kicad_pro` | Open this one in KiCad 9 |
| `flaps.kicad_sch` | The circuit, one A3 sheet |
| `flaps.kicad_pcb` | The board: 90.6 × 43 mm, 2 layers, 1.6 mm, parts on the front only |
| `flaps.kicad_sym`, `flaps.pretty/` | Symbols and land patterns that KiCad's own library does not have, from the makers' drawings |
| `flaps.3dshapes/` | Simple bodies for the 3D view, drawn for this project |
| `jlcpcb/` | What JLCPCB needs: Gerbers and drills (zip), parts list, placement list |

Every part has its JLCPCB number in the field `LCSC`.

## The board

- The outline has a notch at each end. The antenna of the ESP32 hangs in the left one, the antenna of the radio in the right one, so both have free air around them and nothing passes the rectangle.
- Ground covers both sides, joined by 259 extra vias. The back carries only short links, so the ground under the tracks stays whole.
- Nothing but ground runs on the front under the metal of the USB socket.
- Screw holes: 3.2 mm, 40.3 × 35.2 mm apart, for heads up to 6 mm. Plastic screws are better at the left: they are 13.7 mm from the Wi-Fi antenna, Espressif asks for 15 mm without metal.
- Spacers: about 3 mm, or 5 mm once a cable (J3) or your own radio (J2) is soldered.
- Use one radio at a time: with your own module fitted, its antenna is 2.5 mm from the soldered one.

## Ordering at JLCPCB

2 layers, 1.6 mm, 1 oz, green, Economic assembly on the top side. J2, J3, the test pads and the screw holes are left empty on purpose.

The angles in the placement list are JLCPCB's, not KiCad's: they were fitted so that JLCPCB's own footprints land on the pads of this board. Exporting the list from KiCad directly would turn Q1 to Q4, D1, U2 and the buzzer the wrong way. Compare every part in JLCPCB's preview before paying, and check that the USB socket sits at the edge.

## Pins

| GPIO | Use | On the prototype |
| --- | --- | --- |
| 10, 0, 11 | radio SCK, MOSI, MISO | same |
| 1, 7 | soldered radio CE, CSN | same |
| 22, 23 | your own module's CE, CSN | same as the second module of `nrf24_check` |
| 19 | keep-open button, also on the cable | same |
| 9 | BOOT button | same |
| 12, 13 | USB | same |
| 20, 21, 2 | light: red, green, blue, on = high | new |
| 18 | buzzer, 2.7 kHz | new |
| 15 | light on the cable | new |
| 6, 3 | interrupt of the soldered radio, of your own module | new, not used yet |
| 8 | only a pull-up, needed to start in download mode | was the light |
| 4, 5 | free | free |

## What the firmware has to learn

`firmware/autoclose` 1.3.0 should run on this board as it is, with the light and the buzzer off. To use everything:

- light: PWM on GPIO 20, 21 and 2 instead of `rgbLedWrite()` on GPIO 8
- buzzer: `tone()` on GPIO 18. A capacitor lets only a tone through, so a pin that stays high cannot hold the buzzer on
- radio: a choice between the soldered module (CE 1, CSN 7) and your own (CE 22, CSN 23)
