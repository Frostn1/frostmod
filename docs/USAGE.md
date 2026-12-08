# FrostMod — running it & command-line reference

`frostmod.exe` is a resident launcher: you start it, it waits for the game,
injects `frostmod.dll`, and stays open as a console that lists your mods, streams
the log, and lets you trigger a reload. This page documents every flag, key, and
file.

## Quick start

    frostmod.exe

That's the whole thing — **no flags needed**. With no arguments it:

- waits for `mxbikes.exe`, then injects `frostmod.dll` (and re-injects on every
  relaunch, so a rebuilt DLL always takes effect),
- enables **live mod reload** (press **`R`** / **`F8`** after dropping in a `.pkz`),
- enables the **server-browser spam filter** (hides cheat/ad "ghost" servers), and
- shows the **in-game overlay**.

Run it as the **same user** as the game, and **elevated** if the game runs
elevated (otherwise injection fails with an access error).

## Command-line flags

Flags are optional. Order doesn't matter. Anything that isn't a recognized flag is
treated as an explicit path to the DLL.

### Common

| Flag | Argument | Default | What it does |
|------|----------|---------|--------------|
| *(none)* | — | — | Reload **and** the server filter are both on. |
| `--install-startup` | — | off | Run FrostMod automatically at every login (minimized) so it's always watching and injects when MX Bikes starts. Also keeps running now. Per-user, no admin. |
| `--uninstall-startup` | — | — | Stop running at login (removes the entry above). |
| `--no-filter-servers` | — | filter **on** | Turn the server filter off (reload only; leaves the browser untouched). |
| `--filter-servers` | — | *(already on)* | Force the filter on. Redundant now that it's the default; kept for clarity. |
| `--game <id>` | `mxb` \| `gpb` \| `krp` | `mxb` | Which title to attach to. On `gpb` (GP Bikes) reload is **off** — its offsets are derived but unconfirmed and crashed the game (see `--unsafe-reload`). On `krp` (Kart Racing Pro) reload is off because its offsets are not derived at all yet: the plugin loads and the overlay and session block work, and one capture run closes the gap (`tasks/kart-racing-pro-port.md`). The server-browser filter is MX Bikes only on both. |
| `--process <name>` | exe name | `mxbikes.exe` | Inject into a process by image name (`gpbikes.exe`, `kart.exe`). `--game` is the friendlier form of the same thing, and both now set the mods folder and the plugin identity alike. |
| `--mods "<path>"` | folder | `Documents\PiBoSo\<title>\mods` | Watch a different mods folder. The default follows `--game`/`--process`, so GP Bikes reads GP Bikes' folder and Kart Racing Pro reads `Kart Racing Pro\mods`. |
| `<path>` | `.dll` path | `frostmod.dll` next to the exe | Positional: load a specific DLL build. |

### Advanced / diagnostic

| Flag | Argument | Default | What it does |
|------|----------|---------|--------------|
| `--update` | — | — | Download the latest release's `frostmod.exe` + `frostmod.dll` and install them (close MX Bikes first — the DLL is locked while it runs), then relaunch. |
| `--no-update-check` | — | check **on** | Skip the startup check that asks GitHub whether a newer FrostMod release exists. |
| `--wait <ms>` | milliseconds | `400` | Delay between spotting the game and injecting. Raise it (e.g. `--wait 2000`) if early injection ever destabilizes startup. |
| `--dump-serverlist` | — | off | Log the raw master server-list blob to `[srvlist] …` lines (for tuning filter rules). |
| `--capture-master` | — | off | RE diagnostic for the **mimic master server** — hooks the `ws2_32` exports and logs only master (UDP 54200 / resolved `mx-bikes.com` IP) traffic to `[cap]` / `[cap.hex]` / `[cap.str]` lines. Read-only. Open the online browser and/or run a local `mxbikes.exe --dedicated`, then share `frostmod.log`. |
| `--probe-mount` | — | off | RE diagnostic only — logs the content-loader's arguments (`[mount] …`). Not needed for normal use. |
| `--unsafe-reload` | — | off | Run the reload on a title whose step table hasn't been confirmed — today that means **GP Bikes, where it has crashed the game**. Only worth arming to collect a log: every step is written to `frostmod.log` *before* it runs, so the last `[reload] step …` line names the loader that faults. Send that log in. |
| `--unsafe-reload-from=<n>` | step number | `1` | As `--unsafe-reload` (which it implies), but skips straight to step `n`. On GP Bikes the reload dies on **step 1 (`tracks`, `0x139A0`) every time**, so `--unsafe-reload-from=2` asks the one question that log can't answer: if steps 2–13 then complete, that single loader is unsafe to re-run; if step 2 dies the same way, replaying *any* loader from this call site is what kills the game. |

## Controls

### Console (the `frostmod.exe` window)

| Key | Action |
|-----|--------|
| `R` | Reload mods |
| `D` | Dump the current server list to the log |
| `Q` / `Ctrl+C` | Quit (the game keeps running) |

### In-game (works in fullscreen)

Press **`F8`** to open the FrostMod **menu** (top-left). While it's open, press an
item's key; `Esc` or `F8` closes it. Everything lives here instead of a separate
F-key per feature.

| In the menu | Action |
|-------------|--------|
| `1` | Refresh paints |
| `2` | Refresh gear and paints |
| `T` | Refresh tracks |
| `B` | Refresh bikes |
| `3` | Reload all mods (rescans content from disk, with a progress bar) |
| `4` | Change bike / gear — in the pits, swap bike, paint and rider gear without leaving the server |
| `5` | Bike model swap — swap a bike's model (whole file set) for another (see below) |
| `6` | Server announcements — show or hide a FrostServer's styled messages |
| `G` | Watch gfx.cfg — a saved bike `gfx.cfg` goes onto the bike without a restart (see below) |
| `S` | Material shaders — upgraded lighting on the game's own materials, on or off (see below) |
| `7` | Overlay size — steps 75 → 200 %; the menu stays open so you can see it change |
| `8` | Toggle the corner hint overlay |
| `9` | Hide overlay — everything FrostMod draws, for recording (see below) |
| `0` | Rebuild riders (load new gear models) |
| `K` | Change menu key (see below) |
| `C` | Camera — the dynamic first-person camera: position, FOV, movement, look and OpenTrack (see below) |
| `R` | Roost and dust — toggle wheel roost, dust, landing and crash dirt (off by default) |

Roost uses the live wheel and rider telemetry for your bike and nearby riders; it does not
change track, bike or game files. Its `frostmod_radar.cfg` keys are `roost=`, `roostamt=`
(clods and spray, 0..2), `roostdust=` (0..2), `roostcrash=`, `roostothers=`, `roostmax=`
(500..6000 particles), `roostback=`/`roostdown=` (contact offsets, metres), and
`roostdebug=`. Defaults are off, strengths 1, crash and other riders on, 2000 particles,
0.72 m back and 0.2 m down.

#### The dynamic first-person camera

`F8` > **`C`** in the pause menu opens the camera panel. Up/Down picks a row, Left/Right changes
it (hold to step faster), `Esc` closes it; the change shows straight away on the paused view.
MXB App's Settings > Camera writes the same settings, and a running game picks them up within
a second. It only changes the helmet view: Shift+C to another camera and the game's own is
back.

| Row | What it does |
|-----|--------------|
| Dynamic camera | On or off (off by default) |
| Preset | Subtle, Racing or Cinematic: how much the view moves |
| Forward / back, Up / down, Left / right | Where your eyes sit, in cm |
| Pitch | Tilt the view up (+) or down (-) |
| FOV | Vertical field of view; "the game's" leaves it alone |
| Look into turns | The view turns with the steering |
| Tilt with the bike | The view leans further with the bike |
| Smoothing | How gently the view follows |
| G-forces and bumps | The head dips under braking, rocks back on the gas, drops on landings |
| Look with | Off, the right stick, or the mouse while the right button is held |
| Look range | How far the look turns |
| OpenTrack | Your head moves the view (see "Head tracking with OpenTrack" below) |
| Goggle / visor | Off, a rounded goggle lens and foam edge, or a lightly tinted visor |

In `frostmod_radar.cfg` these are `camon=`, `camx=`/`camy=`/`camz=` (metres), `campitch=`,
`camfov=`, `camsteer=`, `camlean=`, `camsmooth=`, `cammotion=`, `camlook=` (0/1/2),
`camlookdeg=`, `camopentrack=`, `camotport=` and `camgoggle=` (0 off, 1 goggle, 2 visor).

#### Head tracking with OpenTrack

1. Install [OpenTrack](https://github.com/opentrack/opentrack/releases) and set up your tracker
   (webcam, phone, TrackIR-style clip) in it as usual.
2. In OpenTrack set **Output** to **freetrack 2.0 Enhanced** and press Start. ("UDP over
   network" to `127.0.0.1`, port `4242`, works too.)
3. Turn on the dynamic camera and its **OpenTrack** row (F8 > C, or MXB App > Settings > Camera).

The game itself loads OpenTrack's FreeTrack client, but its helmet view does not turn with it,
so the camera does that. Your head pose is added on top of everything else: your eye position,
pitch and FOV, the look into turns, the tilt, the g-force motion and the stick or mouse look all
still apply. To flip an axis that turns the wrong way, use OpenTrack's own Options > Output
(invert yaw/pitch/roll); to recentre, use OpenTrack's centre key.

#### Changing the menu key

`F8` is the default. If it clashes with another tool (ReShade takes screenshots on `F8` for
some people), pick another key:

1. Press `F8`, then **`K`** (Change menu key). The bottom line reads *press the new key*.
2. Press the new key. Hold Ctrl, Shift or Alt with it for a combination (`Ctrl+F9`).
   `Esc` cancels and keeps the old key.

The new key works straight away, shows in the menu and the corner hint, and is saved as
`menukey=` in `frostmod_radar.cfg` next to `frostmod.log`. You can also write it there by hand
while the game is closed: `menukey=F9`, `menukey=Ctrl+F8`, `menukey=Shift+Alt+Insert`.
Names are `F1`–`F24`, `A`–`Z`, `0`–`9`, `Num0`–`Num9`, `Insert`, `Delete`, `Home`, `End`,
`PageUp`, `PageDown`, `Pause`, `ScrollLock`, and `VK_xx` for any other virtual-key code.
Delete the line to go back to `F8`.

Some keys are refused, because the menu would be hard to get back into: `Esc`, a modifier on
its own, mouse buttons, `F7` (clean view), `Ctrl+Shift+H` (Coach overlay), and on their own
a letter, a digit, `Enter`, `Space`, `Tab`, `Backspace` or an arrow (they need Ctrl, Shift or
Alt). A refused or unreadable `menukey=` line in the file keeps `F8` and says why in
`frostmod.log`.

Everywhere these docs say `F8`, read your menu key.

With `devmenu=1` in `frostmod_radar.cfg`, any developer rows appear at the bottom of the
menu.

With `memdiag=1` in `frostmod_radar.cfg` (read at game start; off by default), FrostMod
counts what the game uploads to OpenGL (textures by internal format and size, buffer
objects) and every 10 s and on each track load writes `[memdiag]` lines to `frostmod.log`
with those live totals next to the process's PrivateUsage / WorkingSet / PagefileUsage. It
only counts; nothing the game does changes. For the rest of the address space,
`scripts\memmap.ps1 -ProcessId <pid>` sums the live game's committed memory by Image
(per module), Mapped and Private, read-only.

With `texcompress=1` in `frostmod_radar.cfg` (read at game start; off by default, still
experimental), FrostMod asks the graphics driver to store MX Bikes's big uncompressed
textures as DXT (DXT1 when the texture is opaque, DXT5 when it has alpha), which shrinks the
driver's copy in system RAM 4-8x. Only textures the game itself uploads with their pixels,
a power of two and at least 256 px on a side (`texcompressmin=N` to change it) are touched;
render targets, small textures, alpha/luminance and float formats, screen-sized art and
anything a plugin draws are left as they are. A texture the game later updates in place is
turned back into its original format before the update. The log gets a `[texcompress]`
line every 10 s while it works, with what was swapped and why the rest was left;
`texcompressdebug=1` also checks for a GL error after every swap (and undoes that swap if
there is one) and logs each one.

With `nantrap=1` in `frostmod_radar.cfg` (read at game start; off by default, a diagnostic),
FrostMod watches MX Bikes's physics step for the first invalid floating-point operation (a
0/0, inf-inf or square root of a negative: where a NaN is made) and logs where it happened,
with the registers and the stack, as `[nantrap]` lines. The same record goes in a
`frostmod-crash-*-nan1.json` file that MXB App sends with the crash reports, as kind
`nan_first_fault`, even if the game does not crash. The game computes the same values it
does without it. One report a session (`nantrapmax=N`, up to 8, for N different places);
after that the trap turns itself off until the next start. A bike's first 20 ms on track run
untrapped: the game makes a harmless invalid op there on every spawn. If the game has updated and the
step's bytes no longer match, it stays off and says so in the log.

With `nantrap=1` FrostMod also keeps the last 2 seconds of your bike's tyre state (wheel spin,
tyre sample radius, a sample point, ground contact, chassis speed) and writes them to a
`frostmod-nan-ring-*.csv` file next to the log when the trap fires, when the first NaN height
query is refused, or when the game crashes. It only reads; the game runs the same. The crash
report names the file as `nanRing`. `tyrelog=0` keeps the trap and drops the ring. The newest
12 files are kept.

When MX Bikes's physics turns your bike's state into numbers that are not numbers (NaN), the
game used to crash on the next physics step. FrostMod now checks every bike after each step and
puts one that went NaN back on the track with the game's own reset, where it was a moment
before, and logs a `[nanrecover]` line. A bike whose numbers are fine is never touched.
`nanrecover=0` in `frostmod_radar.cfg` turns it off; if the game has updated and the bytes it
relies on no longer match, it stays off and says so in the log.

The overlay sizes itself to your screen, so it takes up the same share of a 4K display
as it does of a 1080p one. Row `5` is on top of that, for when you want it bigger (or
smaller) than that. The size and the toggles persist across restarts, in
`frostmod_radar.cfg` next to `frostmod.log`.

### Hide overlay (menu `7`)

`F7` hides **everything FrostMod draws** — the corner pill, the menu and any panel.
It is stronger than the overlay toggle at menu `6`, which only drops the corner hint. Press
it again to bring it all back; it is also on the menu at F8 → `7`.

The key keeps working while the overlay is hidden, and F8 brings the overlay back before
opening anything — so you cannot get stuck looking at a UI you can't see. It is not
remembered between sessions: it is something you turn on to record.

**The game's own HUD and the replay control bar are not FrostMod's to hide.** Turn the HUD
off in MX Bikes' own options; the replay bar belongs to the game's interface, and the only
thing FrostMod could do to it is destroy the window, which would take the transport
controls with it. So it leaves both alone.

### Bike model swap (menu `3`)

In MX Bikes a bike lives at `mods\bikes\<Bike>\` as loose files. A "model" is the whole
top-level file set — `model.edf` (the mesh) **and** its `.hrc`/`.cfg` lineup/alignment files,
which are tuned to that mesh and swap together. Only `paints\` (universal liveries) stays put.

1. Add each alternative model as a **folder** in the bike's library:
   `mods\bikes\<Bike>\FrostMod Models\<Name>\`, containing that model's full file set
   (`model.edf` + its `.hrc`/`.cfg`). Create the `FrostMod Models` folder if it isn't there.
2. F8 → `3`, pick the **bike**, then pick a **variant**. Enter swaps its files in and reloads
   — the new model appears without a restart.
3. The model you were using is auto-saved back into the library (as `Original` on the first
   swap), so you can always pick it again to revert. `paints\` is never touched.

If the model files are locked (you're currently riding that bike), the swap rolls back with
the bike left intact and asks you to exit the bike first.

### Model swaps per rider

FrostMod can draw each remote rider with their rider, helmet, boots and bike model swaps when
the same swaps are installed locally. This is visual only: physics, collision and hitboxes do
not change. Set `modelsync=1` in `frostmod_radar.cfg` and turn on **Share model swaps** in MXB
App's paint sync settings. MXB App's paint sync supplies the model IDs, and a friend needs the
same swap installed to see it.

For bike swaps, FrostMod makes catalog folders named `<Bike>~xxxxxxxx` from models in the
bike's `FrostMod Models` library. They are safe to delete while the game is closed; FrostMod
creates them again when model sync is on.

Reloading (menu `1`, or `R` in the console) makes new tracks, bikes, and skins appear
immediately — no restart, no loading screen.

### Watch gfx.cfg (menu `G`)

Off by default. When on, saving the loose `gfx.cfg` of a bike you have loaded puts its grip
positions, lever axes and angles, chain ratio, shock link and rider offset onto the bike within
a second, in the pits or on track. Each changed value is logged as a `[gfx]` line. Names, files,
textures and the exhaust still need a rejoin; the status line says so when you change one. The
setting is kept as `gfxwatch=1` in `frostmod_radar.cfg`. Keys, units and frames:
[GFX_CFG.md](GFX_CFG.md).

### Material shaders (menu `S`)

Off by default. When on, FrostMod upgrades the lighting in MX Bikes' own material shaders as
the game loads them. There is no ReShade and no extra pass: the game's GLSL is rewritten in place.

- **Specular**: shiny materials (helmets, visors, chrome) get energy-conserving Blinn-Phong: a
  tighter highlight that fades out at its edge rather than clipping to flat white, and none on
  a side facing away from the sun. Low-shininess materials, like most bike plastics, keep the
  game's own broad sheen exactly; the two blend between shininess 12 and 32.
- **Reflections**: Schlick Fresnel on the cubemap reflection, so surfaces reflect less head-on
  and more at the edges, within each material's own minimum and maximum.
- **Normal maps**: renormalised, with an optional strength.
- **Shadows**: four taps instead of one, which softens the edge a little.

Only shaders FrostMod recognises are changed, by a hash of their exact source. Another game
build, or a shader it doesn't know, is left as the game wrote it, and the log says so. If an
upgraded shader fails to compile or link, the game's own is put back and the log says why.

`S` in the menu turns it on or off and saves the choice. **`Ctrl+Shift+S`** switches between
upgraded and original while you ride, for a side-by-side look; that switch isn't saved. Every
`[shaders]` line in `frostmod.log` names a replaced shader or says what was left alone.

Settings in `frostmod_radar.cfg` (edit with the game closed; integers, percent):

| Key | Default | What |
|-----|---------|------|
| `shaders=` | `0` | `1` turns it on |
| `shaderbump=` | `100` | normal-map strength, 0–300 |
| `shaderspec=` | `100` | specular strength, 0–300 |
| `shaderfresnel=` | `80` | how far the reflection curve moves to Schlick, 0–100. At `100` the live switch can't relink reflective materials and leaves them as they were. |
| `shadersoft=` | `100` | shadow tap spread, in percent of one texel of a 2048 map, 0–400. `0` keeps the single tap. |
| `shadertone=` | `0` | `1` adds a soft highlight shoulder above 80 % brightness |
| `shaderkey=` | `Ctrl+Shift+S` | the live switch key |
| `grade=` | `0` | `1` adds a minimal colour grade on the final image (with `shaders=1`) |
| `gradebright=` / `gradecontrast=` / `gradesat=` | `100` | brightness 50–150, contrast 50–150, saturation 0–200 |

## Files

All of these live **next to the binaries** (the folder containing `frostmod.exe`
and `frostmod.dll`), so the launcher and the injected DLL always agree on them.

| File | Purpose |
|------|---------|
| `frostmod.log` | The live log, streamed into the console. Falls back to `%TEMP%\frostmod.log` if that folder is read-only. |
| `frostmod_serverfilter.yaml` | Your server-filter rules. Auto-created on first run with a documented header, and auto-upgraded when the shipped defaults change (the old file is backed up to `.bak` first). Edit it and reload (`R`) to apply — see the comments inside, or the rule types below. |
| `frostmod_filter.flag`, `frostmod_dumplist.flag`, `frostmod_probe.flag`, `frostmod_unsafe_reload.flag` | Internal on/off markers the launcher writes so the DLL knows which optional hooks to install. You don't edit these; the flags above manage them. |
| `frostmod_cmd.json` | One command from [MXB App](https://github.com/Frostn1/mxb-app) — `{"verb":…}`, today `reload_mods`, `refresh_paints` (after a paint sync), `refresh_gear` (a gear model changed), `set_rider_looks` (the model IDs learned by paint sync), `refresh_tracks` (only tracks changed), `refresh_bikes` (a bike changed: bikes, series and bike paints), `reload_bike_gfx` (a bike's `gfx.cfg` was saved; `bikeId` = the bike folder) or `refresh_bike_model`. The app writes it, the DLL acts on it and remembers it, and nothing deletes it. `%TEMP%\frostmod_cmd.json` is read as well, because that is where MXB App on Windows writes. |

### Running inside a Wine prefix (Linux and macOS)

MXB App starts `frostmod.exe` inside the same prefix as the game — Proton's on
Linux, your CrossOver/Whisky/Wine bottle on macOS — which is the only place it can
do its work: the game it injects into is a Windows process in that prefix, and so
is FrostMod. Nothing here needs a flag for it, but two things follow from where the
app is standing:

- **It signals with a file, not an event.** MXB App is a native Linux or macOS
  process outside the prefix, so it cannot pulse `Local\FrostModReload`. Reload from
  the app arrives as `reload_mods` in `frostmod_cmd.json` instead, which the DLL
  picks up within about a fifth of a second. `R` in the console and `F8` in game are
  unaffected — those are already inside.
- **v0.13.0 or newer.** Older builds only read that file when an event told them
  to, so an older FrostMod in a prefix reloads on `F8` and ignores the app.

On macOS the app leaves FrostMod in its own data folder rather than copying it into
the bottle, and reaches it as `Z:\Users\…` — so a bottle whose `Z:` drive has been
removed can't be driven from the app at all. Add one mapped to `/` in the wrapper's
drive settings.

### Server-filter rules (`frostmod_serverfilter.yaml`)

A small YAML file. A server is hidden if its name **contains any `names` entry** or
**matches any `regex`** (both case-insensitive). Edit and reload (`R`) to apply.

```yaml
hideUnjoinable: false   # ping '---' - unreliable at list time, keep off
hideEmpty: false        # hide 0-player servers
hideLocked: false       # hide password-locked servers
maxPerIP: 0             # 0 = off; else hide servers past N from one IP per refresh
names:                  # case-insensitive substrings
  - che4ts
  - kaizo
regex:                  # ECMAScript; single-quote to keep backslashes literal
  - '(che[a4]ts|k[a4][il1]z[o0]|\.pr0\b)'
```

The shipped defaults target cheat/ad "ghost" spam only (so legit servers stay) — add
your own `names`/`regex` entries to hide more (hosting ads, Discord/URL self-promo, …).
Every server is logged as `[srv] … HIDE` (hidden) or `keep` (shown) so you can see
exactly what the rules did. `hideUnjoinable` shows `---` for *every* server at
list-build time, so leaving it off is correct. The file is versioned: when the shipped
defaults change it's rewritten and your old copy is kept as `.bak`.

## Run as a plugin instead

Drop `frostmod.dlo` into the game's `plugins` folder and the game loads it at
startup — no launcher needed (`frostmod.exe --game <id> --install-plugin` does it for you).
You lose the console (mods list / log stream / `R`), but reload (`F8`), the overlay, and the
filter all still work, as far as they are ported for that title. Details:
[PLUGIN.md](PLUGIN.md).

## Notes

- **Offline use only.** Don't inject during online sessions.
- If the console shows no output from the DLL, the folder may not be writable, or
  the game isn't calling the present hook yet — check `frostmod.log`.
