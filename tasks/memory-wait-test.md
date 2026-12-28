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
