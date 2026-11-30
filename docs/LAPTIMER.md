# Lap timer on a model

FrostMod draws live lap data onto any part of a model whose texture is one of the **frost_**
templates: a watch face, a dash on the bars, a display on a jersey or a number board. Each part
shows one value, chosen by the template it wears, and updates every frame.

## The templates

| Template | The part shows | Small line underneath |
| --- | --- | --- |
| [`frost_laptimer`](laptimer/frost_laptimer.png) | the current lap, `m:ss.000` | `L` last lap, `B` best lap of the event |
| [`frost_lastlap`](laptimer/frost_lastlap.png) | the last lap | `LAST LAP` |
| [`frost_pb`](laptimer/frost_pb.png) | your personal best on this track and bike | `PERSONAL BEST` |
| [`frost_racebest`](laptimer/frost_racebest.png) | the best lap anyone has set in this session | `RACE BEST` |
| [`frost_position`](laptimer/frost_position.png) | your place, `P3/12` | `POSITION` |

All five are 512 x 256 in [`docs/laptimer/`](laptimer/). Other sizes:
`python tools/laptimer/make_template.py --size 256x128` (writes all five, PNG and TGA).

## Making a display part

1. Give the part its own material, with the template for the value you want as its colour
   texture. Keep the file name (`frost_pb.png` and so on) so the next person sees what it is.
2. Map the part's UVs onto the whole image, the right way round: the image as you see it in an
   image viewer is what the rider sees on the part.
3. Export the model as usual (Frost Converter, or your own exporter) and ship it.

With FrostMod running, the part shows its value. Without it, the part shows the template.

FrostMod finds the part by the texture's pixels, not by the material's name: the game never
tells a plugin what a material is called, only hands the graphics driver pixels. The template
carries the value in its bottom band, so naming the material after it is for people; using
the right image is what counts.

## Rules for the texture

| Rule | Why |
| --- | --- |
| Width and height are powers of two, at least 64 x 32. 2:1 reads best. | The game wants power-of-two textures, and the time needs width. |
| Keep the top and bottom sixteenths exactly as the template has them: 16 checkered cells, the **top band starting black** on the left, the bottom band starting light. | That is how FrostMod finds the texture and tells which way up it is. The grey of the bottom band's light cells is what says which value the part shows. |
| The image is the part's own texture, not a corner of an atlas. | FrostMod redraws the whole texture. |
| Keep it opaque and uncompressed (PNG or TGA, not DDS). Don't colour-correct the bands. | The bands are read from the pixels the game decodes. |
| Paint whatever you like between the bands. | It is only seen without FrostMod. |

Several parts and several models can use the templates at once.

## What the values mean

- **Current lap:** before the first time across the line in a run it counts the out-lap from
  when the rider went on track. It stops while the game is paused, and shows `-:--.---` after
  riding back over the line, until the next crossing.
- **Last lap:** the game's own time for the lap just finished, cut laps included.
- **Personal best:** the best valid lap you have ever done on this track with this bike, kept
  in `frostmod_laptimer_pb.ini` next to `frostmod.log` (one `track|bike=ms` line each). A cut
  lap never counts.
- **Race best:** the best valid lap in this session, from the game's classification (every
  rider) and your own laps. It starts over with each session (practice, qualify, race).
- **Position:** your place in the game's classification of this session, and how many riders
  are in it. `P-` until the game has classified anyone.

All of them are the local rider's view: other riders wearing the same model show your values
on your screen.

## Settings

In `frostmod_radar.cfg` (read at game start):

- `laptimer=0` turns it off; the parts then show the templates.
- `laptimerdebug=1` logs every texture the game uploads, with the pixels where the bands should
  be, as `[laptimer] upload tex ...` lines in `frostmod.log`. A texture that is found logs
  `[laptimer] model texture N (WxH, ...) is a frost_<value> face`. Use it when a part stays blank.

## Test model

`python tools/laptimer/make_test_model.py --out "<Documents>\PiBoSo\MX Bikes\mods\rider\protections" --second pb`
writes **Frost Lap Timer**, a rider protection with two displays on the chest and the back:
the current lap on top and the `--second` value (`lastlap`, `pb`, `racebest` or `position`)
underneath. Pick it in the rider's Protection slot and go on track. It is built from the
templates alone and carries no game files.

Not for number plates: the game paints the rider's number onto the plate texture itself, so a
template there never reaches the screen as made.
