# Enclosure

A two-part box for the soldered board of `docs/stage1-wiring.html`: a base, and a
lid that clicks on. Outside 67 × 85 × 35 mm. Not printed yet, so the fits are
drawn but not tried.

The design with sliders, print steps and a preview is a private page (owner
only): https://claude.ai/artifact/FyNLnMgBRAYu7K4G8Ye5AE. Change sizes there, then
export again. The files here are copies.

| File | |
| --- | --- |
| `flap-closer.3mf` | both parts laid out with their settings, for Bambu Studio, OrcaSlicer, PrusaSlicer or Cura |
| `base.stl`, `lid.stl` | the same parts one by one, already on their printing side |
| `source/` | the design as text (Partdown 3) |

## Print

- PLA or PETG, 0.2 mm layers, 3 walls, 25 % infill, no supports, about 50 g.
- White or natural plastic: the board's light shines through a window 0.6 mm thin
  in the lid.
- No carbon or metal filled filament, it blocks the radio.
- Print the lid first. It is the shorter print and shows whether the button hole
  and the window are right.

## What to measure first

These come from a photo of the board or from usual sizes, not from a ruler:

| Size | In the drawing | Slider |
| --- | --- | --- |
| Perfboard | 60 × 80 × 1.6 mm | Perfboard width, length, thickness |
| Top of the perfboard to the underside of the USB ports | 4 mm | USB opening starts above the perfboard |
| Solder and wires under the perfboard | at most 5 mm | Room under the perfboard |
| Antenna past the right edge | 1.8 mm | Room for the antenna on the right |
| Push button | 12 mm hole, up to 22 mm deep behind the lid | Button hole, Room above the perfboard |

## Fit the board

1. Solder the buzzer and the button wires (`firmware/autoclose/README.md`, "Added
   parts"). The buzzer goes on the free half of the perfboard, under the ring of
   seven holes.
2. Lower the board into the base, USB ports in the opening. It rests on four
   corners. Three posts of the lid hold it down.
3. Screw the button into the lid, then press the lid on near its four catches.
4. To open, lift the lid at the slot opposite the USB ports.

A 3 mm hole in the lid reaches the BOOT button with a thin stick, which does the
same as the added button.

Keep the box away from metal sheets and at least 30 mm from Blum's power supply,
and its cable clear of the lift arms.
