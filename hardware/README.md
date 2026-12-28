# Circuit board

The board that replaces the perfboard prototype: ESP32-C6, a soldered nRF24L01P module, 8 holes for a module of your own, USB-C, RGB light, buzzer, three buttons. KiCad 9, made for JLCPCB (2 layers, parts on the front only).

**Status, 28.12.2026: the circuit is drawn and checked, the board is not drawn yet. Nothing has been ordered.**

| File | What it is |
| --- | --- |
| `flaps.kicad_pro` | Open this one in KiCad 9 |
| `flaps.kicad_sch` | The circuit, one A3 sheet |
| `flaps.kicad_sym`, `flaps.pretty/` | Symbols and land patterns that KiCad's own library does not have, from the makers' drawings |

Every part has its JLCPCB number in the field `LCSC`.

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
