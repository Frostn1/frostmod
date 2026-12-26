# FrostMod — Architecture & Plugin Documentation

FrostMod is a single `frostmod.dll` that (a) live-reloads the MX Bikes mods folder
and (b) filters spam "ghost" servers from the browser. It can be loaded **two
ways**, and runs the same code either way.

The same binary serves **MX Bikes, GP Bikes and Kart Racing Pro** — same engine, three
builds. It works out which one it is in from the host process and adjusts: the plugin
identity, the payload layouts, the mods folder, and which features are ported at all.

## How it loads

| Mode | How | Entry point | Notes |
|------|-----|-------------|-------|
| **PiBoSo plugin** (recommended) | Drop `frostmod.dlo` in the game's `plugins` folder (or run `frostmod.exe --install-plugin`) | game calls `Startup()` | Loaded by the game at startup — before the one-time mods scan — with no injector, no `CreateRemoteThread`, no SteamStub timing race. |
| **Injected** | Run `frostmod.exe` | `DllMain` | Fallback / dev loop. Streams the log to a console, watches the mods folder, re-injects on relaunch. |
| **Standalone** | The same binary as `gi.dlo` in `plugins` (the mxb-mods download) | game calls `Startup()` | Full plugin mode with no MXB App: settings in `gi.ini` beside it, files in `plugins\gi\`, the app-only outputs off. Stands down beside the app's `frostmod.dlo`. See `src/standalone.h`. |
| **Session plugin** | The same binary, copied into `plugins` as `frostmod_session.dlo` (MXB App does this) | game calls `Startup()` | Publishes the session and nothing else — no hooks, no overlay, no offsets. Safe to load *beside* the injected copy. |

Both of the first two paths call `EnsureInit()`, which starts `Init()` **exactly once**
(guarded by an atomic flag) — so if the DLL is both in the plugins folder *and* injected,
it still initializes only once. That guard is per *module*, though, and a `.dlo` and a
`.dll` are two modules: two full copies in one process would install the same hooks twice.
Session-only mode is how the third row avoids that.

## Session-only mode

**Why it exists.** `EventInit` carries the name of the server the client joined, and it is
the only place that name appears. The game delivers it to plugins it loaded itself from
`plugins\*.dlo` — never to a DLL somebody injected. So MXB App, which drives FrostMod by
injection, could not tell which server any of its players were on; paint sync had no roster
to scope itself to, and voice chat had no room to key on.

**How it is chosen.** From the module's own file name, at load: a copy named
`frostmod_session.dlo` (`session::kSessionPluginFileName`) runs session-only. There is no
flag file to lose, nothing to get out of step with the binary, and no window in which the
mode is not yet known. A hand-installed `frostmod.dlo` is a different name and keeps full
plugin mode, which is what someone who installed it by hand asked for.

**What it does.** Answers the three identity functions, returns a telemetry rate from
`Startup()` so the game keeps it loaded, and fills its block from `EventInit`, `RaceEvent`
and `EventDeinit`. Every other callback returns immediately, `Init()` never runs, and
`Draw()` hands back zero quads and zero strings.

**Its own block.** It publishes to `Local\FrostModPluginSession`, not the block the
injected copy writes. One seqlock with two independent writers in it would corrupt under
exactly the interleaving that is hardest to reproduce; the app reads both blocks and takes
the server name from this one and the grid from the other.

## PiBoSo plugin interface (what we implement)

Each PiBoSo game loads every DLL in its `plugins` folder and validates it by calling the
three identity functions; if they don't match it unloads the DLL, silently. **The values
are per title**, so FrostMod answers as whichever game is hosting it — resolved from the
host process image at load time, because the game can ask before our init thread has run.
They live in `GameOffsets` (`src/offsets.h`) and are pinned by `tests/offsets_test.cpp`.

| Title | `GetModID` | `GetModDataVersion` | `GetInterfaceVersion` | Source |
|-------|-----------|---------------------|-----------------------|--------|
| MX Bikes | `"mxbikes"` | `8` | `9` | [mxb_example.c](https://www.mx-bikes.com/downloads/mxb_example.c) |
| GP Bikes | `"gpbikes"` | `12` | `9` | [gpb_example.c](https://www.gp-bikes.com/downloads/gpb_example.c) |
| Kart Racing Pro | `"krp"` | `6` | `9` | [krp_example.c](https://www.kartracing-pro.com/downloads/krp_example.c) |

**If a game update changes them, that game will reject the plugin and these must be
updated.** Until v0.15 FrostMod answered `"mxbikes"` / `8` to every host, which is why
plugin mode worked on MX Bikes and did nothing whatsoever on GP Bikes.

The rest of the mandatory pair:

| Export | Signature | We return / do |
|--------|-----------|----------------|
| `Startup` | `int Startup(char* savePath)` | Records `savePath` (game data folder), (re)ensures our hooks are up, returns `3` (telemetry rate 10 Hz; unused but must be valid to stay loaded). |
| `Shutdown` | `void Shutdown()` | Logs; hooks tear down with the process. |

All exports are `extern "C" __declspec(dllexport)` (undecorated names on x64).

We also implement the optional **`Draw()`** callback (`void Draw(int state, int* nQuads,
void** quads, int* nStrings, void** strings)`) — the sanctioned overlay path. On
track/spectate/replay the game calls it and we hand back arrays of quads + strings
(normalized `0..1` coords, ABGR color) for the engine to render; see *Feature 3* below.
We also consume the **rider-data callbacks** for the radar + outline HUD (see below):
`RunTelemetry()` (our own world position, so we can identify "me"), `RaceTrackPosition()`
(every rider's live world position + yaw each update), and `RaceAddEntry()` /
`RaceClassification()` (race number → name + laps-done, for the lap-status coloring). We
reset the rider table on `RaceSession()` / `RaceDeinit()`. All are read-only. The rest
(`SpectateVehicles/Cameras`) stay omitted; none of these expose the server list or the
mods directory, which is why filtering and refreshing are done with function hooks
(below), not through the API.

### Feature — Radar + lap-aware rider outlines (F8 → `4` / `5`)
A racing-spotter HUD built only on the callbacks above (no memory reads of other players).

- **Radar** (`4`): a heading-up disc, top-right. World deltas to each rider are rotated by
  our heading so a blip at the top is directly ahead; `PageUp`/`PageDown` change range.
- **Outlines** (`5`): a screen box around each on-screen rider. The plugin API does not
  expose the camera view-projection matrix, so we capture it from the fixed-function GL
  pipeline (hook `glMatrixMode`/`glLoadMatrixf`, compose `VP = P·MV`, validate per frame by
  projecting our own position). If no valid VP is available, the outline degrades to a
  screen-edge directional arrow from the radar bearing — always something on screen.
- **Lap colors** (both): white = same lap, red = a rider lapping you (a lap ahead),
  blue = a rider you are lapping (backmarker), from `m_iNumLaps`.
- Toggles + range persist in `frostmod_radar.cfg` (next to `frostmod.log`), which also
  holds the overlay size (`uiscale`, menu `6`).

**Calibration — settled.** The world-axis and yaw conventions (`GroundUV`, `RAD_YAW_SIGN`,
`RAD_YAW_OFFSET` in `src/frostmod.cpp`) were confirmed against PiBoSo's own SDK header and
cross-checked against [MXBMRP3](https://github.com/thomas4f/mxbmrp3) (MIT), which renders a
working radar for the same games from the same callback. Ground plane is `(X, Z)` with Y up;
rotate by `+yaw`; no offset — all three as originally written.

The bug was the **unit**. `SPluginsRaceTrackPosition_t::m_fYaw` is *degrees from north*, and
it was being passed straight to `cosf`/`sinf`, which take radians. That doesn't tilt the
radar slightly — it scales the heading by 57.3, so a rider held dead ahead swings from +86°
to −139° across four degrees of real heading change. It read as "the radar is broken", and
no combination of the two sign constants could have fixed it.

**Still needs the Windows tester:** the outline's GL view-projection capture, not the radar.
The one-shot `[esp/diag]` log lines (`GL_VERSION`/`GLSL`/`RENDERER` + a short matrix-flow
dump) tell us whether the fixed-function VP capture is viable or a shader/uniform capture is
needed.

### Where the plugin goes
The plugin file is **`frostmod.dlo`** (a byte-for-byte copy of `frostmod.dll` — the game
auto-loads plugins named `*.dlo`). Drop it into the game's **`<install>\plugins\`** folder,
next to the game exe (e.g. `…\steamapps\common\MX Bikes\plugins\`, or
`…\common\Kart Racing Pro\plugins\`) — no `.ini` needed. Or run
**`frostmod.exe --install-plugin`** to copy it there for you (auto-detects a running
game, or pass the folder: `--install-plugin "…\MX Bikes"`). Add `--game krp` / `--game gpb`
when installing for a title other than MX Bikes, so it looks for the right exe.

### Payload layouts differ per title
The callback *names* are identical across the three games; the *structs* are not.
`src/pluginsdk.h` holds one transcription per title, and `PluginAbi` picks the right one:

| | MX Bikes | GP Bikes | Kart Racing Pro |
|---|---|---|---|
| `RaceTrackPosition` element | 28 B, ends `m_iCrashed` | 28 B, ends `m_iCrashed` | **24 B, no crashed flag** |
| `RaceClassification` header | 16 B | 16 B | **20 B** (extra `m_iSessionSeries`) |
| classification entry | 36 B | **40 B** (`m_fBestSpeed`) | **40 B** (`m_fBestSpeed`) |
| `EventInit` payload | 820 B, has server name + GUID | 652 B, **neither** | 748 B, **neither** |

Two consequences worth knowing: a size guard written against MX Bikes' 28-byte element
throws away every kart on the grid (the radar just stays empty), and on a title whose
event carries no server name the session block takes it from `RaceEvent`'s `m_szName`
instead — the only string that names the session there.

Note that a published example can lag its game: MX Bikes' still describes the event
struct from *before* data version 8 appended the server name, GUID and server type, which
FrostMod reads anyway because production proved they are there. So `EventInit` logs a
`[session] NOTE:` line when a title hands it more bytes than its example describes — that
tail is the same fields, waiting to be derived.

## Init sequence (`Init`, on its own thread)

1. Resolve the log path next to the DLL (`InitLogPath`).
2. `MH_Initialize()` (MinHook).
3. Create the `Local\FrostModReload` event (cross-process reload trigger).
4. Spawn the floating UI window thread (`UiThread`).
5. `WaitForScanner()` — wait until SteamStub has decrypted the game code, then
   verify/relocate the scanner by signature and install the **content hooks**
   (`scanFolder`, `registryReset`). Doing this early is the whole point of plugin
   mode: we're hooked before the game's startup mods scan.
6. Install the **render hooks** (`gdi32!SwapBuffers` now; `opengl32!wglSwapBuffers`
   once that module is loaded) — these drive the per-frame `Tick()`.
7. Load the server-filter config.
8. Log `[init] ready`.

## Feature 1 — mods folder refresh

- `scanFolder` (RVA `0x158be0`) is a **generic** directory scanner:
  `(status, directory, file-extension, out-buf)`. The game calls it for many
  folders; the **mods mount** is the call with extension `"pkz"`. `hkScan`
  captures that call's args (and logs every distinct `dir|ext` seen).
- `registryReset` (RVA `0x159340`) rebuilds the content registry — needed because
  the scanner skips folders it already loaded.
- On **reload**, `DoReloadOnGameThread()` runs the selected **strategy** on the
  render thread (via the task queue drained in `Tick`). There are two families,
  four strategies — **cycle with `F7` in-game or `S` in the console** and watch
  the log to see which one actually makes a new track appear:

  | Strategy | What it does |
  |----------|--------------|
  | **A** `ReplayPkzScan` | Replay the captured `pkz` scan only. |
  | **A+** `ReplayResetThenPkz` (default) | Replay the captured `registryReset`, then the `pkz` scan. |
  | **A++** `ReplayAllContent` | Replay the reset, then **every** captured content scan. |
  | **B** `DirectCallScanner` | *Construct* the call ourselves (`<savePath>\mods`, ext `pkz`, fresh status/out buffers) and call the scanner — works even if nothing was captured. Experimental. |

  All calls go through SEH-guarded wrappers (`SafeCallScan`/`SafeCallReset`), so a
  wrong-argument attempt logs `FAULTED - caught` instead of crashing the game.
- Trigger a reload: `R` in `frostmod.exe`, `F8` in-game, the floating-window
  button, or by signalling `Local\FrostModReload`. Cycle strategy: `S` / `F7` /
  `Local\FrostModCycle`.
- **Note on captured args:** the scanner's `dir`/`ext` (rdx/r8) point into the
  module and stay valid, but the game's `status`/`out` buffers (rcx/r9) were on its
  stack. Strategies A* reuse the captured pointers (empirically fine); strategy B
  passes fresh zeroed buffers instead.
- **Status:** the replay strategies need the startup `pkz` scan captured — i.e.
  loaded before it (plugin mode, or inject-before-launch). If MX Bikes mounts mods
  via a different function than `0x158be0`, that function must be reverse-engineered
  and added to `offsets.h`; strategy B is the fallback to probe direct calls.

## Feature 2 — server-list spam filter

- The master server (`master.mx-bikes.com`, UDP 54200) sends the server list;
  the plugin API does **not** expose it, so we filter inside the client.
- `serverfilter` (`src/serverfilter.{h,cpp}`) is a config-driven rule engine:
  **hide-unjoinable (ping "---", the ghost/ad signal — on by default)**, name
  substring, name regex, `maxPerIP` per refresh, `hideLocked`, `hideEmpty`. Rules
  live in `frostmod_serverfilter.yaml` next to the DLL (written with docs + defaults
  on first run); press `R` to hot-reload.
- The RE is in `offsets.h`: the browser builds `SB_Entry` working copies
  (stride `0x1D8`; name `+0x00`, players `+0xC8`, maxplayers `+0xCC`, **ping `+0xD8`
  where `0xFFFFFFFF` = unjoinable**) and a populate loop (`RVA_SB_POPULATE_LOOP`)
  emits one row each, with a row-skip target (`RVA_SB_ROW_SKIP_TGT`).
- `SB_ShouldHideEntry(void* entry)` in `frostmod.cpp` reads an entry (SEH-guarded)
  and returns show/hide via `serverfilter::ShouldHide` — the callback the loop
  splice will use.
- **Remaining:** the emit is inline (a loop, not a per-row call), so it needs a
  mid-function **code-cave splice** (not a MinHook prologue hook): jmp to a stub
  that calls `SB_ShouldHideEntry(entryReg)` and, if true, jmps to
  `RVA_SB_ROW_SKIP_TGT`, else runs the stolen bytes and returns. To author it
  safely we need, at the splice site (near `RVA_SB_HIDE_EMPTY_BR`): the exact
  address, the register holding the `SB_Entry` pointer, and the overwritten bytes.

## Feature 3 — in-game overlay (hybrid render path)

The overlay (status pill, reload progress bar, F8 menu - or the `menukey=` key - track manager/switcher) has
**two renderers over one shared state**, chosen automatically:

- **Sanctioned `Draw()`** — used on track/spectate/replay in plugin mode.
  `BuildOverlayDrawLists()` fills static quad/string arrays in normalized `0..1` space
  (ABGR color) and `Draw()` hands them to the engine. No GL, resolution-independent, and
  it can't silently hide on a non-GL/core context.
- **GL fallback (`DrawOverlay`)** — immediate-mode GL drawn from the `wglSwapBuffers` hook.
  Covers the cases `Draw()` doesn't fire: **menus / the server browser** (the engine only
  calls `Draw()` in-world) and **injected mode** (no plugin exports are called).

`Draw()` bumps `g_drawCalls`; the swap hook draws the GL overlay **only** when that counter
didn't advance since the previous frame — so on track the sanctioned path owns the frame
(no double image) and everywhere else the GL path takes over. Input (`Tick()`, polled from
the swap hook) is unchanged and feeds both. Font/size for `Draw()` strings assume the engine
default (index 1); quads (panels, highlight, progress bar) need no font.

## Offsets & signature validation

`offsets.h` holds RVAs (base `0x140000000`) **and** AOB signatures. At runtime,
before hooking, FrostMod checks the bytes at each RVA against its signature; on a
mismatch it scans `.text` for the pattern (game updates move code); if it can't be
found, that hook is skipped rather than pointed at the wrong code. Logged as
`[sig] VERIFIED / RELOCATED / not found`.

## Files & IPC

| Path | Purpose |
|------|---------|
| `<dll folder>\frostmod.log` | activity log (exe and dll share it) |
| `<dll folder>\frostmod_serverfilter.yaml` | filter rules (editable) |
| `Local\FrostModReload` | named auto-reset event; cross-process reload trigger (`R`) |
| `Local\FrostModCycle` | named auto-reset event; cross-process cycle-strategy trigger (`S`) |

## mxbcoach.dlo (MXB Coach recorder)

A separate plugin built from the same tree (`src/mxbcoach.cpp`, rules in `src/coachrec.h`),
not part of FrostMod. The MXB Coach app installs it into `<MX Bikes>\plugins\`. It exports
the `Run*` callbacks, `EventInit`/`EventDeinit`, `TrackCenterline`, and `DrawInit`/`Draw`,
asks for telemetry at 50 Hz, and writes one `.mxbc` file per stint on track to
`<save path>\mxbcoach\sessions\<yyyymmdd-hhmmss-mmm>.mxbc`. The records are the game's own
payloads, byte for byte; the layout is documented at the top of `coachrec.h` and pinned by
`tests/coachrec_test.cpp`. MX Bikes only: the other titles send different telemetry structs.

Beside each sample it also records the rider's **pose as the game drew it**: every node of
the local rider's animated skeleton, in the bike's frame (`RIDER_SKELETON` / `RIDER_BONES`).
That one reads the game's memory, so it runs only on the build its layout was read from
(beta21e) and says "unknown build" on any other. See [RIDER_BONES.md](RIDER_BONES.md).

In practice it also shows **live cues**. On `EventInit` it loads
`<save path>\mxbcoach\cues\<track>.<bike>.cue`, else `<track>.cue`, written by the app and
ignored unless it was made for a track of the same length. On `RunInit` it turns cues on only
for a testing event or a race event's practice session. Each `RunTelemetry` sample moves the
cue player (`src/coachcue.h`), and the `Draw` export shows the cue that's up as one line of
text on a dark backing, only while riding. The `.cue` layout, and the rules for lead time, the
gap, the cap per lap and priority, are at the top of `coachcue.h` and pinned by
`tests/coachcue_test.cpp`.

It can also **say each cue out loud**, the moment its text shows. MXB Coach turns this on
with a small file, `<save path>\mxbcoach\cues\voice.ini`:

```ini
[voice]
enabled=1     ; 1 (or true/yes/on) to speak. Off when the file or the key is missing.
volume=80     ; 0-100. Missing or not a number: 80. Applied to the samples, not the device.
voice=female  ; which voice says them: female (the default) or male. An unknown name is female.
```

The plugin reads it on `EventInit`, checks it again on `RunInit` and every 2 s on track, and
re-reads it when its write time or size changes. Speech follows the cue player exactly: only
in practice, only a cue that fires (a skipped cue is never said), and a crash stops it.

Each spoken cue kind has one clip, spoken whatever the cue's text says. Two kinds have none
and are drawn in white without a word: a custom cue (kind 11), and any kind from a newer MXB
Coach than this plugin — `ClipFor` returns -1 and `Speak` bails before it indexes anything, so
a sheet carrying an unknown kind is still accepted in full. That is why adding a kind needs no
`.cue` version bump; bumping the version would make every plugin in the wild refuse the whole
sheet instead. The kinds a clip exists for are therefore not contiguous:

| Kind | Clip | Says |
|---|---|---|
| 1 `BRAKE` | `brake.wav` | "Brake" |
| 2 `OFF_BRAKES` | `off_brakes.wav` | "Off the brakes" |
| 3 `THROTTLE` | `gas.wav` | "Gas" |
| 4 `UPSHIFT` | `shift_up.wav` | "Shift up" |
| 5 `DOWNSHIFT` | `shift_down.wav` | "Shift down" |
| 6 `WIDE` | `go_wide.wav` | "Go wide" |
| 7 `INSIDE` | `cut_inside.wav` | "Cut inside" |
| 8 `SCRUB` | `scrub.wav` | "Scrub it" |
| 9 `STAND` | `stand_up.wav` | "Stand up" |
| 10 `SIT` | `sit_down.wav` | "Sit down" |
| 12 `ROLL` | `roll_off.wav` | "Roll off" |

The clips live in `src/voice/female/` and `src/voice/male/`: 22.05 kHz 16-bit mono PCM WAV,
trimmed, normalised to -1 dBFS peak, each under 1.5 s, about 750 KB in all. CMake embeds them
in `mxbcoach.dlo` as `RCDATA` resources numbered **100 + voice × 20 + kind**, so the female set
keeps 101-110 (the ids it shipped with in v0.22) and the male set takes 121-130, with `ROLL`
on 112 and 132. Kind 11 has no clip and so no id. The stride of 20 leaves room for kinds 1-19;
a kind 20 would land on the next voice's base and needs the stride widened, which moves every
id but the female set's.
`coachvoice::ResourceId` computes the same numbers at runtime, and
`tests/coachvoice_res_test.cpp` checks the built `.dlo` actually carries every one of them —
a clip embedded under an id the plugin never asks for is silence in the game and nothing at
all in the build log.

They are played through winmm's `waveOut`: one device, opened on the first cue spoken, and two
buffers. `PlaySound` isn't used because it plays one sound per process and would cut off other
plugins' audio, such as MXBMRP3's spotter. A new cue that is more important than the one
playing cuts it off (`waveOutReset`); otherwise it isn't spoken, so two never overlap.

**Buffer ownership is the part that has to be right.** A buffer is the plugin's again only when
winmm has *both* finished with it (`WHDR_DONE`) *and* accepted `waveOutUnprepareHeader` for it.
v0.22 and v0.23 took the flag alone as enough and cleared their own "in use" bit whatever the
unprepare returned, so a buffer the driver still owned was refilled underneath it and never
read as finished again. With two buffers that is exactly two clips and then silence for the
rest of the session. Ownership now lives in `coachvoice::Queue`, which has no Win32 in it and
is driven through a full session by `tests/coachvoice_test.cpp`; buffers are drained on every
telemetry sample rather than only when the next cue arrives; and every `waveOut*` call's
`MMRESULT` goes in the log. The rest of the rules are in `src/coachvoice.h`, pinned by
`tests/coachvoice_test.cpp`, which also checks the committed clips — including that none of
them starts part way into a sound, which is what made "Gas" come out as "gss".

The clips are generated by `tools/voice/make_clips.py` with [Piper](https://github.com/OHF-Voice/piper1-gpl),
an offline neural text-to-speech engine, from two voices in the (MIT) piper-voices repository.
Both were trained **from scratch** on **public-domain** recordings, by the same trainer, and
both speak at 22.05 kHz:

| `voice=` | Piper voice | Data |
|---|---|---|
| `female` (default) | [`en_US-ljspeech-high`](https://huggingface.co/rhasspy/piper-voices/tree/main/en/en_US/ljspeech/high) | [LJ Speech](https://keithito.com/LJ-Speech-Dataset/), public domain |
| `male` | [`en_US-norman-medium`](https://huggingface.co/rhasspy/piper-voices/tree/main/en/en_US/norman/medium) | [LibriVox](https://librivox.org) recordings, public domain |

Voices fine-tuned from `lessac` were avoided, because its Blizzard 2013 data is licensed for
research only and that restriction carries into anything fine-tuned from it — which rules out
`joe` (CC0 data, but fine-tuned from `lessac`), `kusal` and `alan`. `ryan` and `hfc_male` are
CC BY-NC-SA, so they are out too. Credits are in `NOTICE`.

Two things in the generator are there for specific reasons, and removing either brings back a
fault the rider reported:

- **The lead-in.** Trimming is gated at -55 dB at the *start* of a clip and -38 dB at the
  *end*. The burst that opens "Gas" runs 45-50 dB below the vowel behind it, so the old
  symmetric -40 dB gate scored it as silence and cut it off — the rider heard "gss". A strict
  gate is still right at the end, where a sensitive one keeps every breath. On top of that,
  0.1 s of digital silence is padded in front of every clip, so it opens on silence and the
  fade-in lands on the pad instead of on the first vowel.
- **The phrase cut.** Asked for one short word, the male voice says it, pauses for most of a
  second, and then says something else entirely: "Brake!" came back 3.7 s long as the word, a
  gap, and an utterance nobody asked for. Level alone can't trim that, because the tail is as
  loud as the word, so everything after the first silence longer than 0.25 s is dropped. That
  is well clear of the gaps *inside* a phrase — the closure in "Off the brakes" runs 50-80 ms.

### The in-game HUD

Round the cue, in practice only (the same rule as the cues) and only while riding (`Draw`
state 0), `mxbcoach.dlo` draws MXB Coach's HUD. It is built in `src/coachhud.h` and pinned by
`tests/coachhud_test.cpp`. Positions are screen fractions laid out for 16:9, with (0,0) at the
top left. They were chosen to stay clear of MXBMRP3's Notices (y 0.099-0.165) and Timing
(y 0.187-0.253) panels.

| Part | Where | Shows |
|---|---|---|
| Cue | 0.30 x 0.05 box, centred on `cue_x`, top at `cue_y` (default 0.5 / 0.285), size 0.040 | the cue that's up |
| Section | directly under the cue box, size 0.022, centred | `name: tip` of the section the rider is in, cut to about 47 characters |
| Gap | y 0.365-0.39, size 0.022, centred with the stance | `vs Coach +0.34`: red when behind Coach's lap, green when ahead |
| Stance | beside the gap | `SIT` or `STAND` from the Sit bind; dimmed when only a guess, hidden when unknown |
| Map | x 0.01-0.13, y 0.77-0.98 | the centreline, north up, the next 5 cue spots, Coach's line ahead, the ghost and the rider |
| Suspension | x 0.86-0.99, y 0.86-0.945 | one bar per end, `F` and `R`: how much travel is in use now, with a red tick where it bottomed. **Off** unless `susp=1` |
| Setup card | x 0.35-0.65, y 0.60-0.72 | `Setup: <file>` and, if the sheet asks, "Stop 2 seconds in neutral to measure sag"; only while stopped (under 0.5 m/s for over 1 s) |

- **The gap** uses MXBMRP3's position-indexed method. Coach's lap is spread over 1000 slots,
  one per 0.1% of the lap, and the rider's elapsed time is compared with the slot for their
  lap position. Time and position are `RunTelemetry`'s `_fTime` and `_fPos`, so a pause stops
  the clock. The rider's lap starts when the position wraps forwards at the line, at the
  moment it was crossed between two samples. Joining mid-lap, or riding back over the line,
  shows no gap until the next crossing.
- **The ghost** is Coach's recorded world x/z at the rider's elapsed time.
- **The trail** is Coach's line for the next 12% of the lap, drawn on the map in blue ahead of
  the rider, from the reference points in the `.hud` sheet. It is walked forward from the
  rider's position *in lap order*, so the piece that wraps past the line joins up instead of
  being drawn straight back across the track. With no sheet — or a sheet with no reference lap
  — nothing is drawn: a line guessed from the centreline would be a wrong line confidently
  drawn, which is worse than a blank map. Off unless `trail=1`.
- **The suspension** is `m_afSuspLength` from the telemetry against `m_afSuspMaxTravel` from
  `EventInit`: `(max travel - length) / max travel`, clamped to 0-1, which is MXBMRP3's reading
  of it (`core/plugin_data_telemetry.cpp`). The published header says only "shocks length",
  which doesn't say which way it runs. The bottomed tick is the deepest each end has reached
  **this stint**, and it resets at `RunInit`. An event that carries no max travel draws no
  bars at all, rather than bars of unknown scale.
- **The map** is 300 line segments walked exactly along `TrackCenterline`'s arcs. The line's
  distance (the first race-data float) makes cue spots, which are measured from the line,
  land in the right place. The rider's dot is the telemetry's world x/z; the centreline's y
  is the world's z.
- **The setup name** is `SPluginsBikeSession_t::m_szSetupFileName` from `RunInit`, without a
  folder. An empty name shows as `default`.
- **Text** uses font 1, which is **the plugin's own font, registered in `DrawInit`** — see
  *The font* below. Widths are estimated at 0.275 x size a character, since the game can't
  measure text.
- **Errors:** the `Draw` body is guarded, like MXBMRP3's `API_GUARD_CATCH`, so nothing throws
  into the game.

**`<save path>\mxbcoach\hud.ini`**, written by MXB Coach:

```ini
[hud]
enabled=1     ; 0 hides everything, the cue too
cue=1
section=1
gap=1
stance=1
map=1
setup=1
susp=0        ; the suspension bars. Off unless asked for
trail=0       ; Coach's line ahead of you, in blue on the map. Off unless asked for
cuts=0        ; cut markers on the map, for track makers. Off unless asked for
cuts_track=0  ; the same markers standing on the track. Off unless asked for
cue_x=0.5     ; centre of the cue box, a screen fraction 0-1
cue_y=0.285   ; its top edge
```

**Without Coach.** Nothing Coach drew is shown unless Coach is open (`coach.ini`, see
`src/coachlink.h`). A missing `coach.ini` counts as not open. `standalone=1` draws the sheets
left on disk with no Coach running; it is off unless set. **Ctrl+Shift+H** in game hides the
whole overlay and brings it back, until the game is restarted.

A missing file or key means on, with three exceptions. The **map** defaults to off when
`plugins\mxbmrp3.dlo` sits next to `mxbcoach.dlo`, because MXBMRP3 draws its own, unless
`map=1` is set. **`susp`** and **`trail`** default to off: they are additions, and a HUD that
grows parts on its own after an update is a worse surprise than one that waits to be asked. A
value other than `0` or `1` keeps the default.

**`cue_x` and `cue_y`** move the cue block, because the default puts it in the middle of the
screen, which is where the rider is looking. `cue_x` is the **centre** of the box and `cue_y`
its **top**, both screen fractions. The section line travels with it — it is the cue's second
line, and would otherwise be left behind. A value that isn't a number between 0 and 1 keeps the
default, and a box pushed past an edge stops at the edge with the section still on screen under
it, rather than going somewhere it can't be read.

The plugin reads the file at `Startup` and `RunInit`, then checks its write time at most once a
second from `RunTelemetry` (never from `Draw`).

### Cut markers (for track makers)

A track's centreline is the list of straights and arcs the game hands `TrackCenterline`, the
same records its `.trh` holds. **Marker N is the start of segment N**, numbered from 0 in the
game's order. The game follows each rider along that line; a cut is the rider's place on it
moving on further than the ground they rode explains. `src/coachcuts.h` has the rules,
`tests/coachcuts_test.cpp` pins them.

Three sources, best first:

| Source | From | When |
|---|---|---|
| `game` | `RaceCommunication`, `m_iCommunication` 2 (penalty), `m_iOffence` 2 (cutting) | race events; any rider, exact lap and penalty |
| `lap` | `RunLap`'s `m_iInvalid` with nothing seen on the lap | testing and practice; the spot is the lap's biggest skip |
| `watch` | `RunTelemetry`: lap progress minus ground ridden over 4 s reaches 25 m | live; confirmed by an invalid lap or a penalty, else written as possible |

With `cuts=1` in `hud.ini` the map shows (even with `map=0`) a dot per marker, the marker the
rider is on in yellow with its number, red dots and numbers where they were cut, "Marker N" and
"Cuts #12 x3 #27 x1" above the map, and a red "CUT marker 12 > 13" box for 4 s on each cut.

With `cuts_track=1` the markers also stand on the track, drawn through the line's camera
(`src/coachcutmarks.h`): two thin posts 4 m either side of the centreline, a faint bar on the
ground between them and the number 2 m up. White at low alpha, amber for the marker the rider is
on, red where they were cut; solid within 45 m, gone past 80 m, faded right under the bike. It
works without the line (`ground=0`) and without a Coach sheet.

Files, under `<save path>\mxbcoach\cuts\`: `<track>.markers.json` (every marker's id, world
x/z and metres past the start line, written on `TrackCenterline`) and `cuts.jsonl`, one JSON line
per cut: `at`, `session` (the event's stamp), `track`, `rider`, `self`, `source`, `confirmed`, `lap`, `marker`, `to`, `x`, `z`,
`pos`, `gain_m`, `penalty_ms`. MXB Coach reads both.

### The font (why text needs `DrawInit`)

`SPluginString_t::m_iFont` is documented as a **"1 based index in FontName buffer"** — the
buffer *this plugin* hands back from `DrawInit`, not a handle to a font the game already has.
`DrawInit` sets `_piNumFonts` to the number of zero-separated filenames in `_pszFontName`, and
those names resolve against the **plugins folder**.

A plugin that registers no fonts can therefore draw **no text at all**: every string it hands
back indexes an empty table and the engine drops it without a word. Quads are unaffected —
`m_iSprite = 0` means "fill with `m_ulColor`" and needs no table — so the symptom is a HUD of
plain boxes and a map with no writing anywhere on it.

Until v0.23 `mxbcoach.dlo` exported no `DrawInit` and still asked for font 1. That is why the
live cue, shipped in v0.19, had never once been seen in game.

Now it embeds one font (`src/font/coach.fnt`, Roboto Mono rasterised to PiBoSo's `.fnt` format,
credits in `NOTICE`) as `RCDATA` resource 200, and `DrawInit`:

1. writes it to `<plugins>\mxbcoach_data\coach.fnt`, creating the folder;
2. hands back that relative path as the single registered font;
3. returns `0` when the pointers are set and `-1` when they are not, as PiBoSo's own
   `mxb_example.c` does.

The file is written **from inside `DrawInit`** rather than shipped beside the `.dlo`, because
that is the only point at which it is certainly on disk before the game reads it, and it means
a recorder installed by any means brings its own font with it. It is rewritten every run, so a
half-written file from a crash can't survive. **Adding or changing a font needs a game
restart**, since `DrawInit` runs once at startup.

### `<save path>\mxbcoach\mxbcoach.log`

One file per run of the game, rewritten each time and capped at 256 KB. It records the
decisions the recorder used to make in silence, which is what makes a report of "the HUD does
not work" answerable:

| Tag | Says |
|---|---|
| `mxbcoach` | the plugin version that is actually running, and when it shut down |
| `paths` | the save path and the plugins folder it resolved |
| `drawinit` | whether the font was written and registered — **if this failed, no text can draw** |
| `hud.ini` | whether the file was found, and every part's on/off as parsed |
| `event` | `EventInit`'s type (testing / race / straight rhythm), track, bike, length, and whether the rider is on a server |
| `cues` / `hud` | which sheet was taken, or that none fitted this track and bike |
| `run` | `RunInit`'s session and whether it counts as practice — with the reason when it doesn't |
| `draw` | the first `Draw` of each stint: its state, practice, and the quad and string counts |
| `voice` | `voice.ini` as read (the chosen voice included), how many clips are loaded, and **every `waveOut*` call with its `MMRESULT`** — a voice that dies part way through a session leaves no other trace, so this is the line that says which call started refusing, and when |
| `cue` | each cue as it fires, with its distance along the lap |

It deliberately holds **no rider name, no GUID and no server name** — a server is recorded only
as the fact that there was one. The wording of each line is pinned by `tests/coachlog_test.cpp`,
since a line that still reads plausibly but no longer says which way a decision went would cost
us the one report we get. The rules live in `src/coachlog.h`.

### `<save path>\mxbcoach\recorder.ini`

Written at `Startup`:

```ini
[recorder]
version=0.24.0
```

MXB Coach reads it to show which recorder **actually ran**, rather than trusting the version of
whatever `.dlo` is sitting in the plugins folder. A player certain they are on the latest and a
stale `.dlo` the game is still holding look identical from the app otherwise. It only appears
once the game has been started with the recorder installed.

**`<save path>\mxbcoach\cues\<track>.<bike>.hud`**, else `<track>.hud`, is written by MXB Coach
alongside the `.cue` and named the same way: the ids made safe for a file name, `.hud` in place
of `.cue`. It's loaded on `EventInit` and ignored unless its track length is within 1 m of the
event's. Write it to a temporary file and rename it, as the `.cue`. It uses the format
`MXHD` v1, little-endian:

| Offset | Type | Field |
|---|---|---|
| 0 | `char[4]` | `"MXHD"` |
| 4 | `u32` | version, `1` |
| 8 | `f32` | track length, m |
| 12 | `u32` | N, reference-lap points, 0-2000 |
| 16 | N x 16 B | per point: `f32` lap position 0..1, `f32` elapsed s, `f32` world x m, `f32` world z m |
| 16 + 16N | `u32` | S, sections, 0-64 |
| then | S x (10 B + text) | per section: `f32` start m, `f32` end m, `u8` name length, name, `u8` tip length, tip |
| then | `u32` | flags: bit 0 = sag prompt on the setup card; the others are 0 |

Rules the plugin enforces:

- **Refused files:** a wrong magic or version, a short file, or a value that isn't a number
  loses the whole file.
- **Reference lap:** position and elapsed time never decrease. The lap starts at the line
  (position 0, 0 s). With fewer than 2 points there is no gap and no ghost.
- **Sections:** metres from the line (lap position x length), `0 <= start < end <= length`,
  in any order.
- **Text:** at most 255 bytes each. Anything past ASCII shows as one `?` per character,
  because the game draws CP1252, so write plain ASCII.
- **Trailing bytes:** anything after the flags is ignored.

The 80-byte example in `tests/coachhud_test.cpp` (`TheBytesAreExact`) is laid out byte by byte:
1650 m, two points, one section `Whoops` / `Stand up` from 100 to 200 m, and the sag flag.

Borrowed from [MXBMRP3](https://github.com/thomas4f/mxbmrp3) (MIT, Copyright (c) 2025-2026
thomas4f, notice in `NOTICE`): the centreline walk (`advanceAlongArc`, `centerlinePositionAt`,
`calculateTrackBounds`), the map fit (`worldToScreen`), the dot and line quads (`addDot`,
`addLineSegment`), the gap lookup (`calculateCurrentGap`) and the lap restart at the line
(`core/lap_timer.h`).

It also records **when the rider sits and stands**. The game tells plugins nothing about the
rider's pose, so the recorder watches the rider's own Sit bind. On `RunInit` it reads
`lastprofile` from `<save path>\global.ini`, then that profile's `profile.ini` (`[input]
sit_direct`: 1 = hold to sit, bind `CTRL_SITDirect`; 0 = press to toggle, bind `CTRL_SIT`;
`[aids] autoridersit`) and `controls.txt` (the bind line). It writes one `STANCE_BIND` record
after `SESSION`, then polls the bind with every sample and writes a `STANCE` record on the
first sample and whenever stance changes.

- A keyboard key (`KEY <scan code>`) is read with `GetAsyncKeyState`, only while the game has
  focus. Stance is unknown while it doesn't.
- A controller button (`BUTTON <GUID> <n>`, the device's DirectInput instance GUID and its
  button number) is read through DirectInput, from that device, in non-exclusive background
  mode: the same device and button the game reads. If the device is attached but DirectInput
  can't open it, buttons 0-9 fall back to the first XInput pad (A B X Y LB RB Back Start LS
  RS), marked as a guess. A device that isn't attached isn't read at all.
- In toggle mode each press flips stance and a crash resets it to standing, so it is marked as
  a guess. Axes (`AXIS`), POV hats (`POV`), plugin controllers (`C_BUTTON`, `C_AXIS`,
  `C_SLIDER`, `C_POV`, `C_DIAL`), an unbound Sit, and auto-sit switched on all record stance
  as unknown.

The byte layouts are at the top of `src/stance.h` and pinned by `tests/stance_test.cpp`. A
reader that predates them skips both records by their length.

It also records **the other riders**, from the `Race*` callbacks, so the app can put the rider
next to the one just ahead, section by section, and see the lines others take through each
corner. Practice and races alike, but only while a stint is recording, like `SAMPLE`.

- `RaceAddEntry` / `RaceRemoveEntry` keep a roster for the event, cleared on `RaceEvent` and
  `RaceDeinit` (the entries arrive when the event starts, often before the rider goes out, so
  `EventInit`/`EventDeinit` don't touch it). A stint opens with one `ENTRY` per rider in it,
  then writes another whenever an entry is added, changed or removed.
- `RaceTrackPosition` becomes a `POSITIONS` record at most 10 times a second of track time,
  stamped with the latest `SAMPLE`'s time. The first comes with the stint's first sample.
- `RaceLap` / `RaceSplit` are written raw, after the latest sample's time, as `RACE_LAP` /
  `RACE_SPLIT`.

The plugin API never says which entry is the local rider. The recorder flags, in each
`POSITIONS` record, the bike within 3 m of its own latest telemetry position (the closest one),
the same way FrostMod's radar finds itself. No bike is flagged before the stint's first sample
or when none is that close.

Tags (in `src/coachrec.h`), little-endian:

| Tag | Record | Bytes | Layout |
| --- | --- | --- | --- |
| 12 | `ENTRY` | 152 | `i32` race number · `u8` 1 riding, 0 left · `u8[3]` 0 · `char[64]` name · `char[40]` bike short name · `char[40]` category (NUL-padded) |
| 13 | `POSITIONS` | 8 + 20 per bike | `f32` track time · `u16` bikes · `u16` bytes per bike (20), then per bike: `u16` race number · `u8` flags (bit 0 crashed, bit 1 local rider) · `u8` 0 · `f32` track position 0..1 · `f32` x · `f32` y · `f32` z (m) |
| 14 | `RACE_LAP` | 36 | `f32` track time, then raw `SPluginsRaceLap_t` (session, race number, lap, invalid, lap ms, split ms ×2, best) |
| 15 | `RACE_SPLIT` | 24 | `f32` track time, then raw `SPluginsRaceSplit_t` (session, race number, lap, split, split ms) |

Size: with 20 riders, `POSITIONS` is 416 bytes a record with its header, about 250 KB a minute
at 10 Hz, next to about 610 KB a minute of `SAMPLE` at 50 Hz. The rest is small: 3 KB of
entries a stint, 44 bytes a lap and 32 a split per rider. The layouts are at the top of
`src/others.h` and pinned by `tests/others_test.cpp`. A reader that predates them skips all
four by their length.

## Key internal functions (reference)

- `Log`, `InitLogPath` — logging to `<dll folder>\frostmod.log`.
- `EnsureInit`, `Init` — one-time startup (see sequence above).
- `WaitForScanner`, `ResolveScanner`, `MatchAt` / `GetExecRange` / `PatternScan` —
  signature validation + AOB scan.
- `hkScan`, `hkReset` — capture the game's content-load calls (all distinct
  `(dir,ext)` scans go into `g_scans`; the `pkz` one into `g_scanArgs`).
- `DoReloadOnGameThread`, `DoDirectCall`, `ReplayReset`, `SafeCallScan` /
  `SafeCallReset`, `CycleStrategy` / `StrategyName` — the reload strategies, queued
  to the render thread via `EnqueueGameThreadTask` / `DrainGameThreadTasks`.
- `Tick`, `hkSwapBuffers` / `hkWglSwapBuffers` — per-frame hook (F8, reload-event,
  task drain, heartbeat).
- `UiThread` / `WndProc` — the floating window.
- `serverfilter::Init` / `Reload` / `ShouldHide` — the filter engine.
- `DllMain`, `GetModID` / `GetModDataVersion` / `GetInterfaceVersion` / `Startup` /
  `Shutdown` — load entry points (injected vs plugin).
