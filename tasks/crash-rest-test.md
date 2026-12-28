# Testing the beta 21g crash guards (PR #302)

Everything here is on `test/crash-rest`. Nothing merges or releases until the game part passed.

## 1. Now, no game needed

`tools/aob/sites.txt` grew by twenty lines since the last push, and `src/aob_sites.h` is still
main's. (`aob/crash-rest` is not enough: some of these are other pieces of the same functions.)
Generate it from this branch's `tools/aob/sites.txt`, with the
same images as last time (beta21g first), check nothing already in it lost its pattern, then run
the host tests:

    python tools/aob/gen.py <beta21g> <beta21f> <beta21e> > table.md
    cmake -B build && cmake --build build --config Release && ctest --test-dir build -C Release

Commit only `src/aob_sites.h` and push it to `test/crash-rest` **and** `fix/crash-rest`.

## 2. In the game, when the rig is free

GAME TEST: **READY** once step 1 is pushed. It goes after the lock test and the leader light race.
Never restart the PC for any of it, and keep to the rig's free-space limit.

First the log on beta 21g: every line below must be there, and no "not what we expect", no
"not applied".

    [crash] <name>: on   for: race order, rider preview, animation lookup, sound, menu model,
                         controller, dash picture, bike pictures, track line, track line id, centre line
    [texture] on:        [replay] guard on:
    hooks: gameFree, gameRealloc, gameMalloc, groove, groundHeight, trackLight, groundPiece,
           listFind, textDraw, textWidth, imageResize, texCompress, texUpload, audioClose, worldWeather

Each crash once with the guard off (`<key>=0`, so we know the test makes it crash) and once on.

| Crash | Key | How to make it | With the guard |
|---|---|---|---|
| MSVCR90+0x1E359, 0x257EF6, 0x25619F, 0x2697E0 | `memguard` | start the game inside a job object with `JOB_OBJECT_LIMIT_PROCESS_MEMORY` a little above what the menus use (try 1.5x), then load a big track | the track loads, `[memory] Windows had no memory left` line, `gi-mem-*.tmp` in %TEMP% while it runs and gone after it closes, also after it is ended in Task Manager |
| the same, no disk | `memguard` | the same with TEMP pointed at a drive with under 2 GB free (a small VHD or USB stick) | may still close; the `[memory]` line says the drive is full |
| 0x288C40 | `soundguard` | test profile, `mxbikes.ini` `[sound] max_sounds=0`, start and click through the menus | menus work, silent, `[crash] sound` line |
| 0x231F6E | `textureguard` | load a track with the texture cache on, quit, cut the last third off the cache files (not `main`), load it again | track loads and looks right, `[texture] the cached copy of` line; a third load has no such line |
| 0x104A30 | `racesortfix` | Straight Rhythm on a local server with three riders in | the round starts, three riders in the start order |
| 0x21E1E0 | `crashguard` | Wolf Creek Mx: load it, sit at the start for two minutes, leave, load it again | no crash, `[crash] dash picture` line if its script asks for a frame it does not have |
| 0xE80B8 | `crashguard` | gear page with a rider mod whose `ui_animlength` is 0 | rider stands still, `[crash] rider preview` line |
| 0x12CD79 | `replayguard` | cut the end off a copy of a replay file, open it, drag to the end | the replay stays where it was, `[replay]` line |
| 0x20A2EC, 0x1FD43F | `textguard` | join and leave a full server five times, scrolling the server list as soon as it shows | no crash; every text in the menus, HUD and chat is the same as with it off |
| 0x142750, 0x21C9D9, 0x1BB0CD, 0x2453A6, 0x295A68, 0x1D360, 0x1EED1C, 0x263815, 0x246C3B, 0x1EC68F, 0x1EE3A5, 0x1F338D, 0x1F6460 | | no way to make these on purpose | the guard is on, nothing else changes |

Results on beta 21g, gi.dlo sha256 3a89b1d8f10da968... (wip/crash-test db12487, same src as 3b81d38), 2026-12-27, crash-game rig (own game copy, own profile, own server on 127.0.0.1:54630):

- Log check: PASS. Clean start, joined our own server, rode Scherer CT onboard, clean quit (exit 0). Every `[crash] ...: on` line, `[texture] on:`, `[replay] guard on:` and all fifteen hooks are in gi.log; no "not what we expect", no "not applied", no crash. The lap was not finished (the autopilot got to 0.98 of the lap, then got stuck on a berm after a reset); the join and the ride were done.
- `memguard` off: crashes as expected. Job limit 1290 MB (1.5x the menus' 878 MB), Testing at Hawkstone: `[memory] guard off by config (memguard=0)`, then access violation at mxbikes.exe+0x257EF6 writing 0x0 (GI crash json + Windows APPCRASH P8 0x257ef6).
- `memguard` on: **FAIL.** Job limit 1310 MB (1.5x 873 MB), the same track: crash at MSVCR90.dll+0x1E4F0 reading 0x0000000000E8FFF8, from mxbikes.exe+0x25760F (the memcpy after gameMalloc in fn 0x257510, so the hooked gameMalloc gave the game NULL for a ~15 MB block). No `[memory]` line (the crash came before the next frame tick), no gi-mem-*.tmp left. Why: at the commit limit the spill cannot open its file. A test program in the same kind of job, filled to its limit with mallocs, gets GetDiskFreeSpaceExW = FALSE (error 3), CreateFileW = INVALID_HANDLE_VALUE (error 8), HeapAlloc(600) = NULL; the same calls before the fill all work, and a mapped 64/150/400 MB temp file does not count against the limit. Both calls need process heap to turn the path into an NT path, and there is none left at that moment. Fix idea: open the first spill file (or keep a reserve block of heap to free just before Map) when the guard is installed, so Rescue needs no fresh heap.
- `memguard` no disk: not run. No drive here has under 2 GB free (C: 53 GB, D: 766 GB, E: 616 GB), and a VHD needs admin.

Second round, 2026-12-27, every row that can run on this PC (gi-A as above; gi-B = the memory-guard builds 556aa12, 3e49a75, 12ec873, which change only memory-guard code):

- `soundguard` (gi-A): PASS. The plain recipe gave no crash in 3 tries. At volume 0 the game plays no sound. With max_sounds=0 the channel list is a malloc(0) block whose bytes were readable heap, and with no audio device the sounds are never loaded. What crashes it: audio on OpenAL Soft's null output (silent), volumes up, max_sounds=0, and the malloc(0) block filled with garbage by the rig (simulated). Off: `access violation (0xC0000005) at mxbikes.exe+0x288C40`, reading 0xFFFFFFFFFFFFFFFF, on the first menu click. On: menus, profiles, bike page, Testing and the track all worked, quit with exit 0, and the log has `[crash] sound: the game has no sound channels, so that sound was not played, instead of the crash at mxbikes.exe+0x288C40. 32 so far.`
- `crashguard` rider preview (gi-A): PASS. The mod set has to be its own riding style (own name and code, picked in the profile): under the stock name and code the game keeps using rider.pkz's set. Off: `integer divide by zero (0xC0000094) at mxbikes.exe+0xE80B8` at the main menu. On: gear page shows the style, the rider stands still (two pictures 2 s apart are the same), `[crash] rider preview: the rider stands at the first frame of its menu animation, instead of the crash at mxbikes.exe+0xE80B8. 8192 so far.`, exit 0.
- `textureguard` (gi-A): FAIL, the test proves nothing. With the guard off the game never crashed, in 6 tries:
  - With texture_quality=0 the cache is never read.
  - With texture_quality=1 the game opens the cut cache files, but its own reader drops them: every short read is in the entry-header reader (+0x256796..+0x25684A, 41 headers), and the data read at +0x2579DB is never short.
  - Files kept at full length with the last third overwritten: no short read, no crash, textures look right.
  - Garbage in every malloc block of 8 KB and up (simulated): no crash.
  - The game never rewrites cache\textures, so "a third load" has nothing new to read.

  Guard on, with the row's cut cache: the track loads and looks right and the rider rides, but there is no `[texture] the cached copy of` line, because the game drops the files before the guard's check.
- `replayguard` (gi-A): FAIL, the test proves nothing at the guarded site.
  - The row's copy (a 1:56 replay recorded on this rig, last third cut, opened and dragged to the end) does not crash with the guard off. The decoder checks the recording's end at every frame boundary.
  - 256 random bytes in the middle: no crash.
  - A 64 KB 0xFF block in the middle, or near the end: crash at `MSVCR90.dll+0x1E513` writing, from mxbikes.exe+0x12C85C <- +0x12CB29 <- +0x12D466 (memcpy in the decoder).
  - Guard on: the cut copy stays put, but there is no `[replay]` hit line. The 0xFF copy crashes the same way as with the guard off: a memcpy fault is outside what the guard catches (its own header says so).
- `memguard` (gi-B rounds 1-3, Testing at Hawkstone, job memory limit = factor x the menus' commit): FAIL at every limit; no ride was possible.
  - Spill files and the `[memory]` line appear every time, and the spill files are gone at once when the game is ended.
  - At 1.5x (6 runs over the three rounds) the render thread hangs in the GL driver (nvoglv64, from mxbikes.exe+0x230561), and the game dies with a stack overflow (0xC00000FD) after about 2 minutes. Round 3 logs `383 MB left to the game`, then `469 MB left`, just before the hang.
  - Guard off, the limit search: crash at 1.5x, 1.75x (1541 MB, MSVCR90+0x1E2ED), 2x (1781 MB, +0x257EF6), 2.25x (1995 MB), 2.5x (2194 MB), 3x (2651 MB: the same driver hang, then 0xC00000FD, so the hang happens without the guard too) and 3.5x (3098 MB). At 4.5x (3976 MB) it loads and rides. The highest limit that still crashes is 3098 MB.
  - Guard on, round 3: at 2.5x (2231 MB) the track loads to the pit (1545 MB spilled, `78 MB left to the game`; the sky is black in the pit picture). To Track then hangs 57 s and crashes at MSVCR90.dll+0x1E277 writing 0x202004, from mxbikes.exe+0x284B01. At 3.5x (3105 MB) it loads to the pit (`0 MB left to the game`) and crashes there, at the same site, writing 0x80804. Some allocation the guard does not see comes back NULL.
- `memguard` no disk: not run. The rig part is ready (the volume query reports 1 GB free, simulated), but the rig went to the next job first.
- Clean start, join, full lap, quit (gi-B round 3): PASS. Joined our own server on 127.0.0.1 and rode a full onboard lap of Scherer CT; the autopilot stuck on a berm the first time, and the second lap went round with no reset. Quit with exit 0. Every `[crash] ...: on` line, `[texture] on:`, `[replay] guard on:` and every hook are in the log, including `[hook] operator new (MSVCR90) hooked` and `operator delete`. No "not what we expect", no "not applied", no crash line.
- Normal session (gi-B round 3), done:
  - joined our own server, pit pages, 3 minutes onboard each way;
  - 181 fps with everything on and 181 with everything off (buffer swaps counted over 180 s);
  - no new log lines, no crash, textures look the same, quit with exit 0 both times;
  - the pit's Replay button opened the replay page in the all-off run; online, the Esc menu's Replay entry is greyed.

  Not run:
  - The display-mode change: Alt+Enter does nothing in the rig's hidden window, and the rig audio is muted, so "sound still works" can't be heard.
  - A race of a few laps on soft ground: the rig went to the next job first.
  - Controller out and back in: no controller here.
- gi-B guard-on passes of `soundguard`, `textureguard`, rider preview and `replayguard`: not run; the rig went to the next job (licence test) after the normal session. Only memory-guard code changed between gi-A and gi-B.
- `racesortfix`: not run, there is no Straight Rhythm track on this PC (searched again in the second round) and it needs three real riders.
- `crashguard` Wolf Creek: not run, the track is not on this PC (searched again in the second round).
- `textguard`: not run, it needs someone else's full server; only our own server is allowed.

Third round, 2026-12-27, the rows the second round left open because the rig was needed (gi-B = 12ec873, sha256 220682bf...; hash unchanged in every run):

- gi-B guard-on pass of `soundguard` (null-output setup): PASS, same as gi-A. Menus, bike page, Testing and the track all worked; `[crash] sound: the game has no sound channels, so that sound was not played, instead of the crash at mxbikes.exe+0x288C40. 16 so far.`; quit with exit 0.
- gi-B guard-on pass of rider preview: PASS, same as gi-A. The rider stands still on the gear page (two pictures 2 s apart are identical over the rider); `[crash] rider preview: ... 4096 so far.`; exit 0.
- gi-B guard-on pass of `textureguard` (cut cache, texture_quality=1): PASS by this row's rule, the same result as gi-A. The track loads and looks right, the rider rides, and there is no `[texture] the cached copy of` line; exit 0. The gi-A row itself stays FAIL (the crash can't be made here).
- gi-B guard-on pass of `replayguard` (cut copy, dragged to the end): PASS by this row's rule, the same result as gi-A. The replay stays at the end, no `[replay]` hit line; exit 0. The gi-A row stays FAIL.
- `memguard`, no disk (simulated: every volume query reports 1024 MB free), job limit 2.5x (2231 MB), Hawkstone: FAIL. The game closes 9 s into the load (`access violation (0xC0000005) at mxbikes.exe+0x257EF6`, writing 0x0), which the row allows, but no `[memory]` line comes at all. 1 GB is under the spill's 2 GB keep-free, so nothing spills. The guard logs only from the frame tick, and there is no frame during a load, so `(the drive is full too)` is never written.
- Normal session, a race on our own server (one rider, no bots, Scherer CT, Event Info "Deformation: 1.0x"), all guards on: PASS. Practice > qualify > warmup > 30 s on the gate ("Pre-Start") > race > Results; no crash line, no "not what we expect", 180 fps over the 16 min race. Only one timed race lap (642 s): the autopilot left the track and stuck there, and after Return To Pit the pit's To Track is greyed during a race. Two tries, as the manager set.
- The same race with all guards off, and onboard pictures of the same groove spot on vs off: not run, the manager stopped the solo race at two tries (both guards on). With guards on, the same spot on lap 1 and lap 2 shows the same braking bumps.
- The same ride with all guards off (gi-B round 3), groove spot on vs off: PASS. A full 16 min race on our own server, guards off: gate start, no crash line, no "not what we expect", 180 fps (on: 180), quit exit 0; its autopilot cut across the track and never passed the groove spot, so the pictures come from a 16 min practice ride on the same server: 180 fps, no crash, exit 0. At lap position 0.45 on lap 1 and lap 2 the grooves form, with the same braking bumps and rut band on the rise, the same depth (road band-pass contrast 8.19/8.24 off vs 8.10/8.04 on) and the same textures; no new log line. On the way: 3 of 4 guards-off joins that landed on the server's "rider is on" session switch logged the session start twice, and all 3 left the rider broken (bike not drawn and no respawn after a fall, or a black track with no telemetry); 0 of 4 guards-on joins did. A practice server already running before the join avoided it.
- Display-mode change in Settings > Graphics (1680x1050, Borderless, back to Windowed 1920x1080), guards on and again all off: PASS. Every change applied and was kept, no crash, it still rides, quit with exit 0. Borderless instead of exclusive Fullscreen: Fullscreen would change the PC's real monitor mode. The GI overlay label at top left goes blank after the first change, with guards on and off alike (GI's overlay, not a guard).
- Sound after the display change (OpenAL Soft null output, nothing can be heard): PASS for the guards. The game opens a new "No Output" device and context after every change, and there is no `(EE)` line. Each device close logs `(WW) Error generated on context ..., code 0xa004, "Deleting in-use buffer 2"`, `1 Buffer not deleted` and `1 AuxiliaryEffectSlot not deleted`, the same with all guards off.
- `racesortfix` (Straight Rhythm + three riders), `crashguard` Wolf Creek (track), `textguard` (full server), controller out and back in: not run, not possible on this PC.

Then a normal session with everything on: menus, bike and rider pages, a track, a join, a race of
a few laps on soft ground (grooves form and look the same), a display-mode change (sound still
works after it), a controller unplugged and plugged back in, a replay. Textures look the same as
with the guards off, no new log lines, same frame rate (compare `gmem` or the overlay's fps, three
minutes on the same track each way: the memory and text hooks run all the time).

Write what happened for each row in this file and push it. If a row fails, stop there and say
which; nothing is released.
