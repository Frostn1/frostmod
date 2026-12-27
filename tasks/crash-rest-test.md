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

Then a normal session with everything on: menus, bike and rider pages, a track, a join, a race of
a few laps on soft ground (grooves form and look the same), a display-mode change (sound still
works after it), a controller unplugged and plugged back in, a replay. Textures look the same as
with the guards off, no new log lines, same frame rate (compare `gmem` or the overlay's fps, three
minutes on the same track each way: the memory and text hooks run all the time).

Write what happened for each row in this file and push it. If a row fails, stop there and say
which; nothing is released.
