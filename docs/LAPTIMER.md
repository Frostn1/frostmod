# Lap timer displays on your model

The game integration can show live lap data on any part of a model: a dash on the bar pad, a
watch, a display on a jersey. You give the part one of the templates below as its texture, and
in game the part shows that value, updated every frame.

| Template | The part shows | Under it |
| --- | --- | --- |
| [`frost_laptimer.png`](laptimer/frost_laptimer.png) | the current lap, `m:ss.000` | `L` last lap, `B` best lap of the event |
| [`frost_lastlap.png`](laptimer/frost_lastlap.png) | the last lap | `LAST LAP` |
| [`frost_pb.png`](laptimer/frost_pb.png) | your personal best on this track and bike | `PERSONAL BEST` |
| [`frost_racebest.png`](laptimer/frost_racebest.png) | the best lap anyone set in this session | `RACE BEST` |
| [`frost_position.png`](laptimer/frost_position.png) | your place, `P3/12` | `POSITION` |

All five are 512 x 256. For another size, `python tools/laptimer/make_template.py --size 256x128`
writes all five (PNG and TGA).

## Add one in Blender: a dash on the bar pad

### 1. Add or select the display part

![Step 1](laptimer/guide/step1_part.png)

Select the part that will show the time, or add one. A thin plate on the rear face of the bar
pad, angled towards the rider, reads best: 2:1 like the template, about 12 x 6 cm. It can be a
separate object or part of the steer mesh, as long as its faces are their own selection.

### 2. Give it its own material

![Step 2](laptimer/guide/step2_material.png)

In the Material tab, add a new material for the display faces only and name it after the
template, `frost_laptimer`. Nothing else on the model may use this material.

### 3. Image Texture node with the template

![Step 3](laptimer/guide/step3_texture.png)

In the Shader Editor, add an Image Texture node, open `frost_laptimer.png` and connect its
Color to the Principled BSDF's Base Color. Leave the image as it is: no colour ramp, mix or
hue node between the image and the shader.

### 4. UV unwrap to fill the image, the right way round

![Step 4](laptimer/guide/step4_uv.png)

In the UV Editor, unwrap the display faces and scale them to cover the whole image, corner to
corner. Check the orientation against the picture: the band that starts **black** on the left
goes at the **top** of the display, as the rider sees it. If the time would read mirrored or
upside down, flip the UVs (`U` / `V` in the UV Editor's scale, `-1`), not the image.

### 5. Check it in the viewport

![Step 5](laptimer/guide/step5_check.png)

Switch the viewport to Material Preview and look at the display from the rider's side. You
should see the checkered band at the top and bottom, the top one starting black on the left,
and the template's face in between. That is what the part shows without the game integration.

### 6. Export or convert with Frost Converter

![Step 6](laptimer/guide/step6_convert.png)

Convert the model as usual (Frost Converter, or your own exporter). The template goes into the
model as a picture like any other; keep it as PNG or TGA.

### 7. Ride with the game integration

![Step 7](laptimer/guide/step7_ride.png)

Install the bike, pick it in the game and go on track with the game integration running. The
display counts your lap from the moment you go on track, starts again at 0 each time you
cross the line, and shows your last and best lap underneath.

## Make your own display

Eight more templates, [`frost_custom1.png`](laptimer/frost_custom1.png) to
[`frost_custom8.png`](laptimer/frost_custom8.png), show whatever your own code draws: a dash with
the readouts you choose, a video, a GIF. Each template is a channel. Put `frost_custom1` on a part
(the Blender steps are the same), and an MXB App extension with the `display.write` permission
draws on channel 1:

```js
mxb.display.draw(1, canvas); // a canvas, image, video or ImageData; 512 x 256 at most
```

The frame covers the whole part, 30 times a second at most per channel, while MXB App runs. Until
something draws, the part shows `CUSTOM 1` and `NO SIGNAL`. Three samples come with the SDK:

- **Metrics Dash** (channel 1): rpm bar with a shift light, gear, speed, lap time, place and the
  gap to the rider ahead, from the same live data as `mxb.game`.
- **Video Player** (channel 2): an MP4 or WebM from the extension, looped and muted.
- **Meme** (channel 3): an animated GIF or a picture.

The API, and how to keep drawing while you ride, are in the SDK's
[extensions docs](https://github.com/Frostn1/mxb-sdk/blob/main/docs/sdk/extensions.md#displays-in-the-game).

## Why doesn't it show?

- **The texture is DDS or another compressed format.** Use PNG or TGA. A compressed picture
  is changed pixel by pixel, and the display is not recognised.
- **The template is part of an atlas.** The display needs the whole picture. Give the display
  faces their own material and their own image, even if the rest of the part shares one.
- **The bands were edited or colour-corrected.** Keep the top and bottom sixteenths exactly as
  they come: no colour management, levels, sharpening, painted logos or a different shade. Only
  the area between the bands is yours to paint.
- **The UVs are flipped or rotated.** The time then reads mirrored or upside down. Flip the UVs
  so the black-first band is at the top, as in step 4.
- **The size is not a power of two, or is smaller than 64 x 32.** Use 512 x 256 (or 256 x 128,
  1024 x 512).
- **The picture is see-through.** Keep it opaque.
- **It's on a number plate.** The game paints the rider's number onto the plate texture itself,
  so a template there never shows. Use a separate part.
- **The lap timer is turned off.** `laptimer=0` in `frostmod_radar.cfg` turns it off; remove
  the line.

## What the values mean

- **Current lap:** counts from when you go on track until the first time across the line, then
  each lap from the line. It stops while the game is paused, and shows `-:--.---` after riding
  back over the line until the next crossing.
- **Last lap:** the game's own time for the lap just finished, cut laps included.
- **Personal best:** your best valid lap ever on this track with this bike, kept in
  `frostmod_laptimer_pb.ini` next to `frostmod.log`. A cut lap never counts.
- **Race best:** the best valid lap in this session (practice, qualifying or race), every rider's
  and yours. It starts over with each session.
- **Position:** your place in this session's classification and how many riders are in it.
  `P-` until the game has classified anyone.

Every value is your own: other riders wearing the same model show your values on your screen.

## Settings

In `frostmod_radar.cfg` (read at game start):

- `laptimer=0` turns the displays off; the parts then show the templates.
- `laptimerdebug=1` writes what the game integration sees to `frostmod.log`, as `[laptimer]`
  lines. A display that is found logs `[laptimer] model texture ... is a frost_laptimer face`.

## Test model

`python tools/laptimer/make_test_model.py --out "<Documents>\PiBoSo\MX Bikes\mods\rider\protections" --second pb`
writes **Frost Lap Timer**, a rider protection with two displays on the chest and the back: the
current lap on top and the `--second` value (`lastlap`, `pb`, `racebest` or `position`)
underneath. Pick it in the rider's Protection slot and go on track. It is built from the
templates alone and carries no game files.
