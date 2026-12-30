# Animate: live screens on your model

Animate draws live data on any part of a model (a watch, a dash, a tach) straight from the game:
lap time, personal best, average lap, rpm, speed, gear and the clock, or your own PNG or GIF. The
rider needs a copy of Animate and the `animate.ini` you send with the model: no MXB App, no game
integration.

## 1. Build it your way

Give the screen its own texture. Call it anything, use any picture, and export your bike as usual.
The texture must be the screen's alone: whatever else uses it shows the screen too. Scale the UVs
over the whole picture, since the screen fills the whole texture.

## 2. Make the screen in the game

1. Press `Home` and choose **Make a screen**.
2. Point at a texture and its part lights up on the bike. Click the one you want.
3. Choose what it shows: lap times, gear, rpm, speed, or your own PNG or GIF. It changes on the bike
   as you click. **Turn** and **Mirror** put it the right way up.
4. **Save**. Animate writes `animate.ini` next to the model.

## 3. Send it

Send the model with its `animate.ini` (and your PNG or GIF, which Save puts beside it):

| The model is | `animate.ini` goes |
| --- | --- |
| a bike in a folder | `mods\bikes\<bike>\animate.ini` |
| a bike in a `.pkz` | `mods\bikes\<bike>.animate.ini`, beside the `.pkz` |
| gear in a folder | `mods\rider\<kind>\<gear>\animate.ini` |
| gear in a `.pkz` | `mods\rider\<kind>\<gear>.animate.ini` |

`plugins\animate.ini` still works for all of them.

## Edit the file by hand

```ini
[my watch]
texture = my_watch
show = tach
units = kmh
glow = on
```

The name in brackets is yours to pick. One section per screen, as many as you want.

| Key | Values |
| --- | --- |
| `texture` | your texture's own name |
| `show` | `lap`, `dash`, `tach`, `gear`, `speed`, `number`, `leader`, a face's folder in `packs\`, or the file name of a PNG or GIF beside the ini |
| `units` | `kmh`, `mph` |
| `turn` | `90`, `180`, `270`: clockwise |
| `mirror` | `on`, `off` |
| `glow` | `on`: the screen lights itself, bright at night and in shade, with a halo round it |
| `canvas`, `background`, `text`, `accent1`, `accent2` | as in the table further down, for `lap`, `dash` and `number` |
| `print`, `triangles` | written by Animate: how it finds the texture in a rider's game. Leave them as they are |

The game never tells a plugin a texture's name, so Animate finds it by its picture: `print` is the
picture's colours on an 8 x 8 grid. Write a section without one and Animate reads the picture from
your `.edf` the next time you load the bike, and adds the line itself. Do that before you pack the
bike into a `.pkz`. When you change the picture and export again, the line is renewed the same way.

The ini is read each time an event opens. A line the plugin doesn't understand is skipped and
written to `plugins\animate.log`.

**The values.** The running lap counts from the line (from going on track until the first crossing).
PB is the rider's best valid lap ever on this track with this bike, kept in
`plugins\animate_pb.ini`. The average is over this event's valid laps. The rev bar fills to the
bike's limiter and turns `accent2` at its shift rpm. Times show tenths, cut like the game's own HUD.

## Screens made with a frost_custom texture

They keep working as they are: one of eight templates, `frost_custom1.png` to `frost_custom8.png`
(in [`laptimer/`](laptimer/)), as the part's texture, and a `[channel<n>]` section. Rims, number
plates and strings of bulbs (`rims`, `number`, `lights`) are made this way, since they need the
template's own layout. [LAPTIMER.md](LAPTIMER.md) has the steps with pictures.

```ini
; the watch on the bar pad
[channel6]
preset = watch
canvas = 232x256          ; the screen's shape in pixels (30 x 37 mm here)

; a dash on the number board
[channel1]
preset = dash
units = mph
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

## Leader lights

Real SuperMotocross bikes carry a green LED strip in a clear rubber sleeve, tied round each fork tube right
under the lower triple clamp, and only the race leader's is lit: the timing loops switch it as the lead changes. `show = leader` is
the same light for a model.

1. **The part.** Model it as one thin ring round each fork leg, its own faces on the steer part (so it
   turns with the fork): about 14 mm tall, 3 mm thick, snug on the tube and square to it, right under the
   lower triple clamp. Zip tie and wire go on a texture of their own, so they stay unlit. The glow has the shape of the part: a thin ring glows as a ring, a tall sleeve as a ball.
   Give it a texture of its own, painted like an LED strip that is off: that is how it looks when it is dark, and
   how riders without Animate see it. UV v across the ring, u round it. Put it in
   every level of detail (`steer`, `steerb`, `steerc`): a leader is mostly seen from 10 to 30 m away,
   where the game draws the lower levels.
2. **The screen.** In the game, `Home` > **Make a screen**, click the band, choose **the leader light**,
   **Save**. Or by hand:

   ```ini
   [leader light]
   texture = leader_band
   show = leader
   glow = on
   ```

   `pattern` (`steady`, `pulse`, `chase`), `accent1` (`00FF40`, SMX green) and `when` work here too.
   A band taller than 64 px of texture takes its size in `canvas` (for example `canvas = 256x128`).
   With `glow = on` a leader light gets a soft light round it in its own shape, 1 to 1.5 cm wide, out to 30 m.
3. **In a race** (race 1 and race 2), the band lights on the bike in P1 and shows its own texture on
   every other bike, whoever's bike it is: yours when you lead, the rider ahead when they do. It is off in
   practice, qualifying and testing, where nobody leads. `when = always` lights it on every bike, which is
   how to check the part. With a `frost_custom` template and `[channel<n>] preset = leader`, the dark band
   is drawn as a dark lens instead.

All bikes of one model share one texture, so the plugin switches each bike's light as the game draws
it: it matches each drawn band to a rider. Onboard, a band under 1 m from the camera is yours, and every
other band goes to the rider at that distance AND in that direction from you (your band shows which way
your bike faces on screen, also with the head turned; the game gives every rider's heading), one band per
rider, so a full gate row is told apart. When your own bike isn't drawn, the way you face is worked out
from the other bands; where that could be either way round, they stay dark. With a chase camera, yours is the band the others fit round best,
and when you watch, the rider you follow is the anchor; there bands are matched by distance and by who is
ahead on the track. That works from
the onboard, chase and follow cameras, which ride with one bike. From a TV camera far from every bike,
or when two riders can't be told apart, the bands stay dark rather than light the wrong bike.
Your own race number comes from the game's entry list: the entry with your rider's name. If no
single entry has it, Animate takes the rider listed right under you (within 0.4 m, nobody else close)
once that has held over 15 m of riding, and until then keeps the last number it was sure of; another
rider is never taken for you because they stand next to you.
`plugins\animate.log` writes a `leader:` line every 2 s in a race when a bike has a leader light: who leads, your race number, and each
band drawn with whose it is and whether it is lit.

What riders see, from a two-client race on Scherer CT (WP 7448 fork with the band):

- The game moves P1 only when a rider crosses a timing line (finish or split). Riding ahead between
  lines, or the leader going to the pit, leaves the light where it is.
- Your own band is lit when you lead, but the number plate hides it from your onboard camera; the
  riders beside and behind you see it.
- Each screen lights the bike its own game puts in P1. After a rider rejoined during the race
  countdown on mxbserver, one client moved P1 and the other kept the old order.
- Riders without Animate see the band's own texture on every bike.

## 4. Animation packs

A pack is your own watch face, one riders can swap to: pictures, a sprite sheet that moves with the
rpm or speed, live values and bars. A pack holds no code, so riders can share packs safely.
Every pack can go on every screen made in the game.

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
more than one. The model's own screen from `animate.ini` always comes first, and a screen that shows
your own picture has no others. The rider's pick
is kept per bike and screen in `plugins\animate\choice.ini`. Packs added or edited while the game
runs are picked up within two seconds.

**The menu.** `Home` opens Animate's menu in game, and closes it. It shows each screen's faces as live
previews (click one to pick it, the same pick `]` and `[` make), Make a screen, and switches for animated
paints, screen glow and updates. While it is open the game takes no keyboard or mouse input.

### pack.ini

`[pack]` comes first. Then the layers, drawn in the order they're written: a later layer
goes on top. A section's name is the layer's type, and anything after a space only tells repeats
apart: `[text]`, `[text gear]`, `[bar rpm]`. Boxes (`x`, `y`, `w`, `h`) are percent of the
canvas, from the top left, and default to the whole canvas.

| `[pack]` key | Values | Default |
| --- | --- | --- |
| `name`, `author` | text, shown in the log | the folder's name |
| `bike` | the bike's folder name, or `*` for any bike | `*` |
| `channel` | the `frost_custom` screen(s) it is for: `6`, or `1, 6`. Screens on other textures take any pack | required |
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

## Updates

Animate updates itself. Each time the game starts it asks for a newer version in the background, and
the new one is used the next time the game starts: the main menu says so. A copy locked to one rider's
GUID gets the new version locked to the same GUID, signed by mxbsecure; a file that isn't signed for
that rider never goes in. `plugins\animate.log` records each step, in lines that start with `update:`.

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

## Need help?

Ask us on Discord: https://discord.gg/nNdq2jfuBa. Send `animate.log` from the plugins folder.
