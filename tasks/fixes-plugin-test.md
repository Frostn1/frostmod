# Game test: frostmod_fixes.dlo, loaded for the first time (fix/fixes-plugin-id)

Up to 0.66.4 the game dropped this plugin, so it has never run in the real game. Use the crash-game rig
(own game copy, own profile, own server). Touch nothing of Sean's, no reboot. Build `frostmod_fixes.dlo`
from this branch and write its sha256 down.

`plugins\` holds only the game's own files plus what the row says. Delete `frostmod_fixes.log` before each row.

| # | do | expect |
|---|---|---|
| 1 | the released 0.66.4 `frostmod_fixes.dlo`, start the game to the menu, quit | no `frostmod_fixes.log`. This proves the cause. If there is a log, stop and say so |
| 2 | the new one, start to the menu | `frostmod_fixes.log` is there, opens in Notepad while the game runs, and has `[terrain] height-query guard live`, `[terrain] second height-query guard live`, `[nanrecover] ON`, `[shock] guard on`, `[mapguard] on`. No `not what we expect`, `not applied`, `guard off` or `FAILED` |
| 3 | go on: Testing on a track, then join our own server and ride three laps, pit, quit | no crash, quits with code 0, log ends with `Shutdown complete` |
| 4 | fps over 3 minutes at the same spot, with the plugin and without it | the same, within 2 fps |
| 5 | the new one plus `gi.dlo` 0.66.4 | `frostmod_fixes.log` says `Game Integration is installed (plugins\gi.dlo)` and `stays off`, with no `[hook]` line; `plugins\gi\gi.log` shows its own guards on, the same as without the small plugin; menu, one lap, quit |
| 6 | the new one plus `frostmod.dlo` 0.66.4 | the same, naming `plugins\frostmod.dlo` |
| 7 | the new one alone, then inject `frostmod.dll` with `frostmod.exe` once the menu shows | no crash, one lap, quit with code 0. The full one should leave the patched places alone (`already hooked`, `not applied` or `not in this build` in its log). Write down what it says |

Write what happened under this line and push it to this branch. Merge and release nothing.
