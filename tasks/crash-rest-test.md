# Testing the beta 21g crash guards (PR #302)

Everything here is on `test/crash-rest`. Nothing merges or releases until the game part passed.

## 1. Now, no game needed

`src/aob_sites.h` is still main's. Generate it from this branch's `tools/aob/sites.txt`, with the
same images as last time (beta21g first), check nothing already in it lost its pattern, then run
the host tests:

    python tools/aob/gen.py <beta21g> <beta21f> <beta21e> > table.md
    cmake -B build && cmake --build build --config Release && ctest --test-dir build -C Release

Commit only `src/aob_sites.h` and push it to `test/crash-rest` **and** `fix/crash-rest`.

## 2. In the game, when the rig is free

GAME TEST: **not yet**. More guards are coming to this branch; this line changes to READY when
they are in. Never restart the PC for any of it.

First the log on beta 21g: every line below must be there, and no "not what we expect".

    [crash] race order: on        [crash] rider preview: on      [crash] animation lookup: on
    [crash] sound: on             [texture] on:                  [replay] guard on:

Each crash once with the guard off (`<key>=0`, so we know the test makes it crash) and once on.

| Crash | Key | How to make it | With the guard |
|---|---|---|---|
| 0x288C40 | `soundguard` | test profile, `mxbikes.ini` `[sound] max_sounds=0`, start and click through the menus | menus work, silent, `[crash] sound` line |
| 0x231F6E | `textureguard` | load a track with the texture cache on, quit, cut the last third off the cache files (not `main`), load it again | track loads and looks right, `[texture] the cached copy of` line; a third load has no such line |
| 0x104A30 | `racesortfix` | Straight Rhythm on a local server with three riders in | the round starts, three riders in the start order |
| 0xE80B8 | `crashguard` | gear page with a rider mod whose `ui_animlength` is 0 | rider stands still, `[crash] rider preview` line |
| 0x12CD79 | `replayguard` | cut the end off a copy of a replay file, open it, drag to the end | the replay stays where it was, `[replay]` line |
| 0x142750, 0x21C9D9, 0x1BB0CD | | no way to make these on purpose | the guard is on, nothing else changes |

Then a normal session with everything on: menus, bike and rider pages, a track, a join, a race,
a display-mode change (sound still works after it), a replay. Textures look the same as with the
guards off, no new log lines, same frame rate.
