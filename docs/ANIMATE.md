# Animate: live screens on your model

`animate.dlo` is one small plugin you ship with your model. It draws live data on the model's
screen parts (a watch, a dash, a tach) straight from the game: lap time, personal best, average
lap, rpm, speed, gear and the clock. The rider needs nothing else: no MXB App, no game integration.

The rider puts `animate.dlo` into `<MX Bikes>\plugins\` and picks your bike. That's all.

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

`animate.ini` says which channel shows which layout. Put it next to the bike's files
(`mods\bikes\<your bike>\animate.ini`). For a bike shipped as a `.pkz`, or for gear, put it next
to the plugin (`plugins\animate.ini`). Animate draws only the channels named here (and those a pack
is made for): a screen on another model, such as a helmet or a tablet, is left alone.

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
| `preset` | `watch`: running lap, PB, average lap<br>`dash`: rev bar with rpm, gear, speed, running lap<br>`single`: one `widget` filling the screen<br>`rims`: glowing rings on the rims that chase round and close into one ring with the speed, `accent1` to `accent2`. UVs: front rim in the top half, rear in the bottom, u once round the wheel, the top of each half on the outer edge<br>`number`: the rider's race number (from their profile) on three plates, filling with the rpm, a neon outline in `accent1`, a white flash on each gear change. UVs: three equal columns, front plate, left, right, each unstretched and upright<br>`lights`: strings of bulbs, one bulb per 16 x 16 cell of the template, see `pattern` and `strings`<br>`leader`: a race leader light, lit only on the bike leading the race, see [Leader lights](#leader-lights) | `watch` |
| `widget` | `lap`, `last`, `pb`, `avg`, `rpm` (number and bar), `speed`, `gear`, `clock`, `pos` (place in the race, `P2/12`), `gap` (behind the leader, `+1.4`; leading, ahead of P2, `-0.9`; `+1L` a lap or more down) | `lap` |
| `canvas` | `WxH`, 16 to 2048 each | watch `232x256`, number `512x256`, leader `256x64`, others `256x128`; lights is always `512x256` |
| `pattern` | lights only. The bulbs go red, green, blue, amber along each string, and an unlit bulb keeps a dim glow of its colour<br>`chase`: every third bulb lit, stepping 8 times a second<br>`twinkle`: every bulb lit, each going out for about a quarter of its own 1 to 3 second rhythm<br>`cycle`: every bulb red, green, blue, then amber, 2 seconds each<br>`allon`: every bulb lit<br>`rpm`: the chase, faster and brighter as the revs rise<br>leader only: `steady`, `pulse` (1.2 beats a second) or `chase` (a bright run sweeping along the band once a second) | lights `chase`, leader `steady` |
| `when` | leader only. `lead`: lit on the race leader's bike only. `always`: lit on every bike, to check the part | `lead` |
| `strings` | lights only: bulbs per string, in chase order, `20, 5, 5, 26`. UVs: keep the template at 512 x 256 and put each bulb on the middle of one cell, 32 across and 14 rows between the bands; bulb 0 is the top-left cell under the band, then left to right, row after row, one string straight after another | one string of all 448 cells |
| `units` | `kmh`, `mph` | `kmh` |
| `background` | hex colour | `000000` |
| `text` | hex colour: the main value | `FFFFFF` |
| `accent1` | hex colour: PB, the gear, labels; the leader light's colour | `00FF40` |
| `accent2` | hex colour: average lap, units, the rev bar past the shift point | `FFB000` |
| `glow` | `on`: the screen lights itself, bright at night and in shade, with a halo round it. `\` turns every glow off and on in game. With Graphics Overhaul the halo is its bloom | `off` |

The ini is read each time an event opens. A line the plugin doesn't understand is skipped and
written to `plugins\animate.log`.

**The values.** The running lap counts from the line (from going on track until the first crossing).
PB is the rider's best valid lap ever on this track with this bike, kept in
`plugins\animate_pb.ini`. The average is over this event's valid laps. The rev bar fills to the
bike's limiter and turns `accent2` at its shift rpm. Times show tenths, cut like the game's own HUD.

## Leader lights

Real SuperMotocross bikes carry a green LED band on each fork tube, just under the front number plate,
and only the race leader's is lit: the timing loops switch it as the lead changes. `preset = leader` is
the same light for a model.

1. **The part.** Model the band as its own faces on the steer part (so it turns with the fork) and give
   the lens faces a `frost_custom` template, UV'd over the whole image: u along the band, v up it. The
   housing is a separate material. Add the band to every level of detail (`steer`, `steerb`, `steerc`):
   a leader is mostly seen from 10 to 30 m away, where the game draws the lower levels.
2. **The config.**

   ```ini
   [channel5]
   preset = leader
   glow = on            ; lights itself, bright at night
   pattern = steady     ; or pulse, chase
   accent1 = 00FF40     ; SMX green
   ```

3. **In a race** (race 1 and race 2), the band lights on the bike in P1 and is dark lens on every other
   bike, whoever's bike it is: yours when you lead, the rider ahead when they do. It is off in practice,
   qualifying and testing, where nobody leads. `when = always` lights it on every bike, which is how to
   check the part.

All bikes of one model share one texture, so the plugin switches each bike's light as the game draws
it: it matches each drawn band to a rider by its distance from the bike nearest the camera (your own
when you ride, the rider you follow when you watch), and by who is ahead on the track. That works from
the onboard, chase and follow cameras, which ride with one bike. From a TV camera far from every bike,
or when two riders can't be told apart, the bands stay dark rather than light the wrong bike. `plugins\animate.log` writes a `leader:` line every 2 s in a race: who
leads, your race number, and each band drawn with whose it is and whether it is lit.

## 4. Animation packs

A pack is your own screen design for a channel: pictures, a sprite sheet that moves with the
rpm or speed, live values and bars. A pack holds no code, so riders can share packs safely.
Several packs can target the same screen; the rider switches between them in game.

Each pack is a folder in `<MX Bikes>\plugins\animate\packs\`, with a `pack.ini` and its PNGs:

```
plugins\
  animate.dlo
  animate\packs\
    big-rpm\pack.ini
    big-rpm\gauge.png
    rev-bars\pack.ini
```

**Switching.** In game, `]` shows the next pack and `[` the previous one, on every screen that has
more than one. The model's own screen from `animate.ini` always comes first. The rider's pick
is kept per bike and screen in `plugins\animate\choice.ini`. Packs added or edited while the game
runs are picked up within two seconds.

**The menu.** `Home` opens Animate's menu in game, and closes it. It shows each screen's faces as live
previews (click one to pick it, the same pick `]` and `[` make), and switches for animated paints, screen
glow and updates. While it is open the game takes no keyboard or mouse input.

### pack.ini

`[pack]` comes first. Then the layers, drawn in the order they're written: a later layer
goes on top. A section's name is the layer's type, and anything after a space only tells repeats
apart: `[text]`, `[text gear]`, `[bar rpm]`. Boxes (`x`, `y`, `w`, `h`) are percent of the
canvas, from the top left, and default to the whole canvas.

| `[pack]` key | Values | Default |
| --- | --- | --- |
| `name`, `author` | text, shown in the log | the folder's name |
| `bike` | the bike's folder name, or `*` for any bike | `*` |
| `channel` | the `frost_custom` screen(s) it is for: `6`, or `1, 6` | required |
| `canvas`, `background`, `units`, `glow` | as in `animate.ini` | |
| `preset`, `widget`, `text`, `accent1`, `accent2` | as in `animate.ini`: used when the pack has no layers | |

| Layer | Keys |
| --- | --- |
| `[image]` | `file`: a PNG in the pack's folder (transparency is kept). `x y w h` |
| `[frames]` | `file`: a sprite sheet, cells left to right then down. `cols`, `rows`, `count` (default `cols` x `rows`).<br>`drive`: `rpm`, `speed`, `gear` or `time`. rpm and speed run `min` to `max` over the cells (`max` defaults to the bike's limiter for rpm, 150 for speed, in the pack's units). gear: cell 0 is neutral, cell 1 first gear. time: `fps`, looping.<br>`x y w h` |
| `[text]` | `show`: `lap`, `last`, `pb`, `avg`, `rpm`, `speed`, `gear`, `clock`, or `label`: fixed text. `color`, `align` (`left`, `center`, `right`). `x y w h`: the text is as big as fits the box |
| `[bar]` | `show`: `rpm` or `speed`. `color`, `back` (the empty part), `shift` (the colour at or past the bike's shift rpm), `max`. `x y w h`: a box taller than wide fills from the bottom up |

A pack that can't be read (no `channel`, a PNG that won't open) is skipped and the reason
written to `plugins\animate.log`; the other packs still load. A line the plugin doesn't understand
is skipped and logged the same way.

Two examples come with this guide in [`animate/packs/`](animate/packs/):

- `big-rpm`: a round tach from a 32-cell sprite sheet (`drive = rpm`), the gear in the middle and the rpm under it.
- `rev-bars`: no pictures: a vertical rev bar that turns red at the shift point, the gear and the speed.

```ini
[pack]
name = Big RPM
bike = *
channel = 6
canvas = 232x256

[frames]
file = gauge.png
cols = 8
rows = 4
drive = rpm

[text gear]
show = gear
x = 35
y = 52
w = 30
h = 22
color = FFFFFF
```

Video isn't played. For a moving picture, put its frames in a sprite sheet with `drive = time`.

## 5. Example: the watch on a bike's bar pad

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
6. **Add `animate.ini`** next to the bike with `[channel6]` and `preset = watch`.
7. **Ship** the bike folder with `animate.dlo` beside it, and tell riders to copy the `.dlo`
   into `<MX Bikes>\plugins\`.

In game, ride a lap: the watch shows the running lap on top, PB in green and the average lap in
amber. `plugins\animate.log` says `texture ... is a frost_custom6 screen` when it finds it.

## Updates

Animate has its own version, apart from the game integration's: 1.0.0 is the first, and the
plugin's file properties say `Animate` and the version. It keeps itself up to date, so riders never need to download it again. Each time the game
starts, it checks the releases at [Frostn1/animate](https://github.com/Frostn1/animate/releases) in the background (tagged
`animate-v1.0.0`, `animate-v1.0.1` and so on). If a newer `animate.dlo` is there,
it downloads it next to itself. The new file goes in only if Windows confirms it is signed by
Creste LLC, and it loads the next time the game starts. `plugins\animate.log` records each step,
in lines that start with `update:`.

A rider who wants to keep the version they have turns updates off in the menu, which writes this
to `plugins\animate.ini` (by hand works too):

```ini
[plugin]
update = off
```

`paints = off` in the same section, or the menu's switch, keeps animated paints still on their first frame.

## With the game integration or MXB App installed

Animate keeps drawing its screens when the rider also has the game integration and MXB App.
A screen MXB App is drawing on (the same `frost_custom` number) is left to the app while it draws,
so the two never fight over one screen. When the app stops, Animate takes it back within
two seconds. Every other screen on the model stays Animate's.
