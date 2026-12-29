# Game test: the memory guard that waits (fix/memory-wait)

Only `memguard` changed since 0.66.3. Same rig as tasks/crash-rest-test.md on `test/crash-rest`: own game
copy, own profile, nothing of Sean's touched, no reboot. Build gi.dlo from this branch.

A fixed job limit can't show this fix, because memory never comes back under it. Windows growing the
page file is a limit that goes up shortly after a request has failed. So the launcher:

1. puts the game in a job with `JOB_OBJECT_LIMIT_PROCESS_MEMORY` at 1.5x what the menus use, and a
   completion port on the job (`JobObjectAssociateCompletionPortInformation`);
2. on `JOB_OBJECT_MSG_PROCESS_MEMORY_LIMIT` (sent when a request fails) waits 200 ms, then raises the
   limit by 512 MB. Every time, as often as it comes.

| # | what | expect |
|---|---|---|
| 1 | `memguard=0`, Testing at Hawkstone | closes, as before (+0x257EF6 or MSVCR90) |
| 2 | guard on, the same, three times | the track loads, looks right and rides; a `[memory]` line with "after a short wait" |
| 3 | guard on, the limit is never raised | closes as in row 1, at most about 5 s later. It must not hang: if it does, run the same with `memguard=0` and say whether that hangs too |
| 4 | guard on, no limit: join our own server, one lap, quit | no `[memory]` line, no crash, same fps as with `memguard=0` over 3 minutes |

The graphics driver may fail in row 2 on its own at the moment the limit is hit, before it goes up. If
row 2 fails that way, write down the module and address and try 2x and 2.5x once each.

Write what happened under this line and push it to this branch. Merge and release nothing.

## Results, 2026-12-28

gi.dlo built from a1171db (sha256 `ba454c3f21900e719157695cafeb3699d36ef7c9f9d586cbbeb37fb940d90830`), MX Bikes beta 21g, RTX 5070,
own game copy and server.

**Row 1 passed at a fixed limit, row 2 passed (3 of 3), row 3 passed, row 4 failed on the lap (no run finished one); the rest of row 4 passed.**

| # | result | what happened |
|---|---|---|
| 1 | passed at a fixed limit; with the raises it closed 1 of 3 times | Fixed limit, 1308 MB: `access violation at MSVCR90.dll+0x1E630`, writing address 0. With the raises: once `MSVCR90.dll+0x1E359`; twice (1.5x and 2x) the game stayed open but Hawkstone had no world, only sky, using 1850 MB instead of 3430. No guard-off run under a limit loaded the track |
| 2 | passed, 3 of 3 | Limits 1295, 1311, 1318 MB, five raises each. Track complete, pictures at the pit and the start spot match a run with no limit, 67-68 s ridden, quit with code 0. `[memory] Windows had no memory left for the game (it asked for 436670560 bytes). 1 times it had some after a short wait, 0 times it did not.` (third run: 4194304 bytes, 3 times). No driver crash, so 2x and 2.5x were not needed. The load stood still for 5.5-6.3 s |
| 3 | passed | 1291 MB, never raised: `0 times it had some after a short wait, 1 times it did not`, then `access violation at mxbikes.exe+0x257EF6` 4 s after the first failed request (2 s with `memguard=0`). Process gone after 7.2 s (5.4 s with `memguard=0`). No hang |
| 4 | failed on the lap; the rest passed | Joined 4 of 4, about 10 minutes on the server each, no crash line, quit with code 0. No `[memory]` line with the guard on. fps on quiet 5 s blocks: 180.9 and 181.1 on, 181.3 and 181.3 off. **No full lap:** the test rider stood still at 0.29 of the lap in both guard-on runs (82 s and 72 s moving). With the guard off it stopped at 0.37 in one run and rode from 0.05 to 0.99, with falls, in the other |

The launcher needs one step more than written above: Windows sends `JOB_OBJECT_MSG_PROCESS_MEMORY_LIMIT` only once per
completion port association. Take the port off the job and put it back after each message, or the limit goes up only once.
