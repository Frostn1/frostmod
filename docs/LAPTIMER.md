# Lap timer on a model

FrostMod draws the rider's live lap time onto any part of a model whose texture is the
**frost_laptimer** template: a watch face, a dash on the bars, a display on a jersey or a
number board. It updates every frame, as `m:ss.000`, with the last and best lap underneath.

## Making the display part

1. Get the template: [`laptimer/frost_laptimer.png`](laptimer/frost_laptimer.png) (512 x 256),
   or make one at another size with
   `python tools/laptimer/make_template.py --size 256x128`.
2. Give the display part its own material whose colour texture is that image. Name the file
   `frost_laptimer` (`frost_laptimer.png` / `.tga`) so it is clear what it is for.
3. Map the part's UVs onto the whole image, the right way round: the image as you see it in an
   image viewer is what the rider sees on the part. FrostMod redraws everything between the two
   checkered bands; the bands themselves stay.
4. Export the model as usual (Frost Converter, or your own exporter) and ship it.

With FrostMod running, the part shows the lap time. Without it, the part shows the template.

## Rules for the texture

| Rule | Why |
| --- | --- |
| Width and height are powers of two, at least 64 x 32. 2:1 reads best. | The game wants power-of-two textures, and the time needs width. |
| Keep the top and bottom sixteenths exactly as the template has them: 16 checkered cells, the **top band starting black** on the left, the bottom band starting white. | That is how FrostMod finds the texture among the game's uploads. It also tells which way up the image is. |
| The image is the part's own texture, not a corner of an atlas. | FrostMod redraws the whole texture. |
| Keep it opaque and uncompressed (PNG or TGA, not DDS). | The bands are read from the pixels the game decodes. |
| Paint whatever you like between the bands. | It is only seen without FrostMod. |

Several parts and several models can use the template at once; every one shows the same time.

## What it shows

- **Big:** the current lap. Before the first time across the line in a run it counts the
  out-lap from when the rider went on track. It stops while the game is paused, and shows
  `-:--.---` after riding back over the line, until the next crossing.
- **Small:** `L` the last lap, `B` the best valid lap of the event (a cut lap never counts as
  best).

The time is the rider's own, from the game's plugin callbacks (track time and lap position, and
the game's own lap times). Other riders wearing the same model show your time on your screen.

## Settings

In `frostmod_radar.cfg` (read at game start):

- `laptimer=0` turns it off; the parts then show the template.
- `laptimerdebug=1` logs every texture the game uploads, with the pixels where the bands should
  be, as `[laptimer] upload tex ...` lines in `frostmod.log`. A texture that is a face logs
  `[laptimer] model texture N (WxH, ...) is a lap-timer face`. Use it when a part stays blank.

## Test model

`python tools/laptimer/make_test_model.py --out "<Documents>\PiBoSo\MX Bikes\mods\rider\protections"`
writes **Frost Lap Timer**, a rider protection with a display on the chest and one on the back.
Pick it in the rider's Protection slot and go on track. It is built from the template alone and
carries no game files.

Not for number plates: the game paints the rider's number onto the plate texture itself, so a
template there never reaches the screen as made.
