# display-lite: live screens on your model

`display_lite.dlo` is one small plugin you ship with your model. It draws live data on the model's
screen parts (a watch, a dash, a tach) straight from the game: lap time, personal best, average
lap, rpm, speed, gear and the clock. The rider needs nothing else: no MXB App, no game integration.

The rider puts `display_lite.dlo` into `<MX Bikes>\plugins\` and picks your bike. That's all.

## 1. Make the screen part in Blender

The screen is found by its texture: one of eight templates, `frost_custom1.png` to
`frost_custom8.png` (in [`laptimer/`](laptimer/)). Each template is a channel, so one model can have
up to eight screens, each with its own layout.

1. **Its own faces.** Model the screen as a flat part (or faces of a part) that nothing else shares.
2. **Its own material**, named after the template: `frost_custom6`. Nothing else may use it.
3. **The template as the colour map.** Image Texture node with `frost_custom6.png`, straight into
   the Principled BSDF's Base Color. No node in between, and leave the image as it comes: the
   checkered bands at the top and bottom are how the plugin finds the screen.
4. **UVs fill the whole image.** Unwrap the screen faces and scale them corner to corner over the
   image. The band that starts **black** on the left goes at the **top** of the screen as the rider
   sees it. If it reads mirrored or upside down, flip the UVs, not the image.
5. **Check it** in Material Preview: bands top and bottom, the top one black-first.

[LAPTIMER.md](LAPTIMER.md) has the same steps with pictures, and a list of why a screen doesn't
show (compressed DDS, a texture atlas, edited bands).

The screen can be any shape. The plugin draws on a canvas you size in step 3 below and stretches
it over the whole texture, so set the canvas to the screen's real shape and nothing looks squashed.

## 2. Export to EDF

Convert with `fbx2edf`, as with any model. The template goes into the EDF like any other texture.

```
fbx2edf watch.fbx watch.edf
fbx2edf bike_steer.fbx model.edf --parts      a bike: each top-level node becomes a part
```

Keep the template PNG or TGA beside the FBX (or in a texture folder you give it). Don't convert it
to DDS.

## 3. The config file

`display_lite.ini` says which channel shows which layout. Put it next to the bike's files
(`mods\bikes\<your bike>\display_lite.ini`). For a bike shipped as a `.pkz`, or for gear, put it next
to the plugin (`plugins\display_lite.ini`). A channel with no section shows the watch layout.

```ini
; the watch on the bar pad
[channel6]
preset = watch
canvas = 232x256          ; the screen's shape in pixels (30 x 37 mm here)

; a dash on the number board
[channel1]
preset = dash
units = mph

; a big gear indicator
[channel2]
preset = single
widget = gear
text = FF3030
```

| Key | Values | Default |
| --- | --- | --- |
| `preset` | `watch`: running lap, PB, average lap<br>`dash`: rev bar with rpm, gear, speed, running lap<br>`single`: one `widget` filling the screen<br>`glow`: a neon tube along outline ribbons (livery)<br>`flames`: flames from the front edge of a panel, longer with the rpm, hotter with the throttle (livery) | `watch` |
| `bands` | `glow`: how many outline ribbons share the texture, 1 to 16 | `1` |
| `widget` | `lap`, `last`, `pb`, `avg`, `rpm` (number and bar), `speed`, `gear`, `clock` | `lap` |
| `canvas` | `WxH`, 16 to 2048 each | watch `232x256`, glow and flames `512x256`, others `256x128` |
| `units` | `kmh`, `mph` | `kmh` |
| `background` | hex colour | `000000` |
| `text` | hex colour: the main value | `FFFFFF` |
| `accent1` | hex colour: PB, the gear, labels | `00FF40` |
| `accent2` | hex colour: average lap, units, the rev bar past the shift point | `FFB000` |

The ini is read each time an event opens. A line the plugin doesn't understand is skipped and
written to `plugins\display_lite.log`.

**The values.** The running lap counts from the line (from going on track until the first crossing).
PB is the rider's best valid lap ever on this track with this bike, kept in
`plugins\display_lite_pb.ini`. The average is over this event's valid laps. The rev bar fills to the
bike's limiter and turns `accent2` at its shift rpm. Times show tenths, cut like the game's own HUD.

## Liveries: glow and flames

The two livery presets animate a part of the bodywork instead of showing numbers. Give the part
its own thin copy of the plastic (a panel 2 to 3 mm off the shroud, or a ribbon 10 mm wide along
an edge) with the template as its texture. The plugin redraws them 30 times a second.

- **flames:** UV the panel as seen from the side, the front edge of the panel at the left of the
  image (u = 0) and its top at the top. Both sides can share the texture. `accent1` is the yellow,
  `accent2` the orange, `text` the white core, `background` the panel colour.
- **glow:** one ribbon per outline, each in its own horizontal band of the image, top to bottom
  in order, `bands` saying how many. In a band the plastic's edge is at the top and u runs once
  round the outline. The tube flows from `accent1` to `accent2`.

```ini
[channel7]
preset = glow
bands = 5
accent1 = 00E5FF
accent2 = FF2BD6

[channel8]
preset = flames
accent1 = FFD21A
accent2 = FF4A00
```

## 4. Example: the watch on a bike's bar pad

The example square watch has its face on `frost_custom6` and ships as `watch_LOD0.fbx`.
To put it on a bike's bar pad:

1. **Open the bike's source blend** and find the steer part (the collection that becomes `steer`,
   with its root, e.g. `steer_root`).
2. **Append the watch.** File > Append > `watch.blend` > Collection > `LOD0`. Move its objects into
   the steer collection and parent them to the steer root, so the watch turns with the bars.
3. **Place it on the pad.** Centre it on the crossbar pad, the case back pressed a few millimetres
   into the foam and the face tilted back toward the rider (25 degrees reads well from the onboard
   camera). Bend the strap round the pad so it doesn't float. Take out anything that hides it from
   the onboard view, such as a tach on a stalk.
4. **Export the steer part** to FBX and convert it with `fbx2edf --parts`, like the rest of the bike.
   Check the part comes back facing forward: an exporter that turns it 180 degrees about the
   vertical needs the root turned the other way before export.
5. **Point the bike at it.** `steer.hrc` names the steer object (`name = wsteer`, or `steera`,
   `steerb`, `steerc` for LODs). Keep the name the converted part has.
6. **Add `display_lite.ini`** next to the bike with `[channel6]` and `preset = watch`.
7. **Ship** the bike folder with `display_lite.dlo` beside it, and tell riders to copy the `.dlo`
   into `<MX Bikes>\plugins\`.

In game, ride a lap: the watch shows the running lap on top, PB in green and the average lap in
amber. `plugins\display_lite.log` says `texture ... is a frost_custom6 screen` when it finds it.

## With the game integration or MXB App installed

If the full game integration runs in the same game, display-lite draws nothing and says
so in its log: the integration draws the `frost_custom` screens from MXB App instead, and two
writers on one screen would flicker. Remove either one and the other carries on alone.
