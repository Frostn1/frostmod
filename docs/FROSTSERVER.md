# FrostServer — dedicated-server map/link API

**FrostServer** is FrostMod's server-side companion. It runs on an **MX Bikes
dedicated server** and exposes, over a tiny HTTP API, *which track the server is
currently running* and *where to download it* (a [mxb-mods.com](https://mxb-mods.com)
link the admin configures).

A FrostMod client can then, for a server whose track you don't have, fetch that
link, hand it to the **[MXB App](https://github.com/Frostn1/mxb-app)** to
download + extract, and live-reload the mods folder — so you go from "missing
track" to "on the server" without leaving the game. FrostServer is the first
piece of that flow; it defines the contract the client and MXB App consume.

The HTTP API is **read-only** and serves nothing but the map names and links you
put in its config. It never touches files outside its own folder.

FrostServer does one thing beyond that API, and it is on by default: it keeps
riders on the far side of the track from going invisible on each other's screens.
That part **does** read and hook game memory, and it **does** change what goes out
on the wire. See [Keeping distant riders visible](#keeping-distant-riders-visible)
for exactly what it changes and how to turn it off. Nothing else in FrostServer
touches the game.

## How it loads

**On a dedicated server: `dinput8.dll`.** A stock dedicated server never loads `.dlo`
plugins. MX Bikes scans `plugins\*.dlo` only when it starts as a game client, and
`mxbikes.exe -dedicated` skips that scan (beta21e, 21f and 21g alike), so `frostserver.dlo`
in a dedicated server's `plugins` folder does nothing. `mxbikes.exe` does load `dinput8.dll`
from its own folder on every start, so FrostServer ships as that file:

1. Copy `dinput8.dll` into the server's folder, next to `mxbikes.exe`.
2. Start the server as usual (`mxbikes.exe -dedicated <port>`).

On a `-dedicated` start it runs all of FrostServer: `frostserver.yaml` (written beside it on
the first start), the HTTP API and every fix below, each with its own key in that file. Its log
is `setupfix-<game port>.log` beside it (`setupfix-54210.log` for `-dedicated 54210`),
rewritten on each start. In a normal game, without `-dedicated`,
it only passes DirectInput through to Windows' own copy: no config is written and no port is
opened, so players see no change. Delete the file to undo.

The first lines of the log show what went in:

```
[config] fixes: setup_guard=1 rejoin_fix=1 crash_guards=1 fair_send=1 (ticks 9) rider_check=log-only physics=''
[http] listening on 127.0.0.1:54210  (...)
[setup] on (beta21g): ...
[rejoin] on (beta21g): ...
[guard] on (beta21g): ...
[fairsend] on (beta21g): ...
[ridercheck] on (beta21g, log-only): ...
```

Each fix says `on (<build>)`, `off by config`, or `not applied` with the reason (usually a game
update that moved the code it hooks). Each also logs a `ran:` line the first time the game
goes through it, once riders are on the server.

**Known gap:** the game hands the track name only to plugins, so through `dinput8.dll`
`currentMap` in `/frostserver/info` stays `null`.

**From the game: `frostserver.dlo`.** The same FrostServer also builds as a PiBoSo plugin. It
learns the running track through the sanctioned `RaceEvent()` callback, but only a game
client loads plugins. It is a *separate* artifact from `frostmod.dlo`. Don't mix them.

There is also a standalone **`frostserver.exe`** that serves the same API with
no game attached — for testing the client / MXB App flow on a dev box:

```
frostserver.exe --track "Red Bud 2024"
```

## Config — `frostserver.yaml`

Written with documented defaults next to `dinput8.dll` (or the plugin) on first run. Edit it, then
restart the server (or the `.exe`) to pick up changes.

```yaml
# frostserver v1
http: true           # false: no HTTP API at all
api_bind: '127.0.0.1' # who can reach the API; '0.0.0.0' opens it to players
# port: 54210        # the API's TCP port; unset = the server's own game port
name: 'My MX Server' # optional friendly name reported in /frostserver/info

fair_send: true      # keep distant riders from going invisible; see below
fair_send_ticks: 9   # how far into a rider's silence to act, in 30ms ticks
rejoin_fix: true     # riders who leave are removed from every screen
crash_guards: true   # the host crash at +0x7A860
setup_guard: true    # beta21f "Cheat - Bike Setup" on every joiner
rider_check: log-only # off | log-only | kick; see below
physics: ''          # physics profile every rider's FrostMod applies here; '' = stock
require_physics: false  # true: refuse a rider whose FrostMod has not proven that profile

# For each track this server runs, its mxb-mods.com download page.
# The KEY is the track name EXACTLY as FrostServer logs it — watch frostserver.log
# for a line like:  [race] current track: '<name>'  — and copy that name here.
# Quote names that contain spaces or ':'.
maps:
  'Red Bud 2024': https://mxb-mods.com/red-bud-2024/
  'Some MX Track': https://mxb-mods.com/some-mx-track/
```

- **`api_bind`** — who can reach the API. The default `'127.0.0.1'` answers this PC only,
  so a new install opens nothing to the internet. Set `'0.0.0.0'` to let players reach it
  at `http://<server-ip>:<port>` (FrostMod's announcements and map links need that), and
  open the port in the firewall like the game port. `'0.0.0.0:54210'` also pins the port.
- **`http`** — `false` turns the API off; the fixes still run.
- **`port`** — the API's TCP port when `api_bind` gives none. Unset (the default), it is the
  server's own game port: `-dedicated 54210` answers on TCP 54210, `-dedicated 54211` on
  54211. So several servers started from one folder, sharing one `dinput8.dll` and one
  `frostserver.yaml`, each get their own. If that port is taken anyway, the server takes the
  next free one and its log says so (`[http] port 54210 is taken (another server in this
  folder?), using 54211`). A port pinned in `api_bind` is used exactly; if it is taken, that
  server's API stays off and its log says why. Each server keeps its own log and counters,
  named by its game port. The plugin's default is 54210. FrostMod asks the game port of the
  server it joined, so with a port set here, or with the plugin on another game port, every
  rider has to set `servermsgport` to match.
- **`name`** — cosmetic; echoed back in `/frostserver/info`.
- **`fair_send`** / **`fair_send_ticks`** — see
  [Keeping distant riders visible](#keeping-distant-riders-visible). On by default.
- **`rejoin_fix`**, **`crash_guards`**, **`setup_guard`** — one fix each, described below. All
  on by default; `false` leaves that part of the server exactly as PiBoSo ships it.
- **`rider_check`** — see [Rider check](#rider-check). `log-only` by default.
- **`physics`** / **`require_physics`** — see [Physics profile](#physics-profile). Off by
  default: stock physics, nothing asked of anyone.
- **`maps`** — the track-name → link table. The key must match the track name the
  server reports; FrostServer logs that exact string every time a race starts, so
  the reliable way to fill this in is to run the track once and copy the name from
  `frostserver.log`.

## Keeping distant riders visible

On a full gate, riders cannot see some of the people they are racing. No bike, no
rider, no name. Those riders are still solid and can still land on someone who
cannot see them, and everyone else on the server sees them perfectly well. It is
worst on whoever is furthest away, which in a race usually means the leader.

The cause is on the server, not on the players' machines. A full gate does not fit
in one update packet, so the server sends each player the riders nearest them first
and drops the rest off the end. The riders furthest away get dropped over and over.
After about a third of a second of that, a player's game stops drawing them.

FrostServer gives a rider who is close to vanishing a slot in the next packet, ahead
of somebody nearer who has updates to spare. **No extra packets are sent and the
packets do not get bigger.** The same bytes go to the same riders at the same rate,
and only the choice of who is in them changes.

### Using it

Nothing to do. Install `dinput8.dll` as above and it is on.

**Only the server needs it.** Players install nothing, change nothing, and do not
need FrostMod for this to help them. The packets reaching them are simply better.

Watch the server's log (`setupfix-<game port>.log`) for the two lines that matter:

```
[fairsend] on: a rider silent for 9 ticks goes to the front of the next packet (their game gives up at 10)
[fairsend] this server is starving riders on a full gate; keeping them drawn from here on
```

The first says the hook is installed. The second appears the first time it actually
rescues somebody, and it is the useful one: it tells you this server *was* dropping
riders off people's screens. A server that never prints it never had the problem,
which on a small grid is normal.

If it cannot install, it says why and leaves the game alone. The usual reason is a
game update moving the code it hooks.

### Settings

| key | default | what it does |
|---|---|---|
| `fair_send` | `true` | `false` leaves the server exactly as PiBoSo ships it |
| `fair_send_ticks` | `9` | how many 30 ms ticks into a rider's silence to act |

`fair_send_ticks` is clamped to 1–9. A player's game gives up at 10 ticks, so 9 is
the last moment that still works, and lower values act earlier at the cost of
bumping nearby riders more often. There is no reason to change it.

Existing configs keep working without these keys and get the defaults. The config
version was deliberately **not** bumped, because a bump rewrites the file and would
put your `maps` list in a `.bak`. A file is only ever rewritten when its first line names
an older version: one saved with a BOM, or with a first line of your own, is read as it is.

### Limits, so nobody is surprised

- On a grid big enough that one packet cannot hold even the starving riders, this
  rotates who is starved rather than ending it. Still better than the stock order,
  which never rotates.
- A promoted rider takes a slot a nearer rider would have had, so that rider waits
  one tick. Riders close to you are sent every tick and have ticks to spare, so
  nothing shows on screen.
- **MX Bikes only.** The addresses are that title's. On GP Bikes or Kart Racing Pro
  it refuses to install and says so.
- There is a client-side half in FrostMod for players on servers that do not run
  FrostServer. It widens how long their game will wait before giving up on a rider.
  That one makes a distant rider visible but smoothed. This one is the better fix,
  because the rider's position stays accurate.

## Riders who leave are removed from every screen

When a rider leaves, the game tells every client to drop them from the rider list but not
from the track. Their bike stays frozen where they left it, on every screen, until each player
leaves the server themselves. If they rejoin, there are two of them.

The game has a function that does remove a rider properly. It frees the server's record and
tells every client to free theirs. It is just never called when someone leaves. `rejoin_fix`
calls it for each bike the leaving client owned, right after the game's own departure code has
run. That is the same pair of effects as the game's own removal, and it is what native
mxbserver does on a disconnect.

`rejoin_fix: true` is the default. Set it to `false` to leave departures exactly as PiBoSo
ships them.

## Crash guards

The game's code for handling a joining client runs on a dedicated server too. One of FrostMod's
crash fixes applies there: the host crash at `+0x7A860`, where the game asks for a rider who is
not in its list, gets no answer written, and copies two lists of whatever length was left on
the stack. FrostServer answers such a request with empty lists instead. `crash_guards: false`
turns it off.

## Riders banned for "Cheat - Bike Setup" (beta21f)

On a beta21f dedicated server every rider who joins is banned within seconds, with
`Ban (Cheat - Bike Setup)` in the server log. The client's game build, bike and saved setups
make no difference, and a beta21e server does not do it.

When a rider's setup arrives, the server checks every setting against the steps the bike
allows. On beta21f the server's list of tyre sizes for the rider's bike comes out empty, so any
tyre size but the first is out of range and the rider is banned as a cheater. The OEM KTM's
rear tyre, for example, offers two sizes on the rider's screen and none on the server.

`setup_guard` re-checks a setup the game rejects, field by field, and logs what failed. It lets
the setup through only when every failure is a tyre size checked against an empty size list on
the server. Any other setting out of range, or a tyre size past a list the server did build,
still gets the game's ban. It only switches on when the game's code matches beta21f exactly; on
any other build it logs that it was not applied and changes nothing.

It comes with `dinput8.dll` (see [How it loads](#how-it-loads)); the log says
`[setup] on (<build>): ...`. `setup_guard: true` is the default (`false` runs the setup check
exactly as PiBoSo ships it). FrostMod has the same fix for players who host from the game,
where plugins do load (`setupguard=0` turns it off there).

## Rider check

Each rider's game tells the server where its bike is, about thirty times a second, and a stock
server takes that as it comes. FrostServer checks every sample against the one before it, with
the same limits mxbserver's `rider_check` uses, so both servers answer a rider the same way:

- a position that is not a number;
- a step longer than 65 m/s allows, or rising or falling faster than 25 m/s;
- a clock running ahead of the server's. A rider's clock may gain 780 ms on the server's
  since their first sample and no more, so a fast clock buys no distance. Samples that arrive
  late or in a bunch, after a stall or over Wi-Fi, are not faults.

A fault is a `[ridercheck] client <id> ...` line in the log (the first 20 from a rider,
then fewer). A reset to the track or a grid placement is one fault. A rider's
next step starts from somewhere new only after 3 seconds in the pits.

```yaml
rider_check: log-only   # off | log-only | kick
```

| Value | What a fault costs |
|---|---|
| `off` | nothing; positions are not checked |
| `log-only` | a log line. A position that is not a number is also dropped |
| `kick` | the same, and 10 faults inside 10 s remove the rider, the way an admin's kick does |

The limits are not calibrated against real races yet: a long fall on a hill track may pass
25 m/s. Read the `[ridercheck]` lines from a few races before setting `kick`. There is no
track-bounds check.

`kick` is not full protection against a teleporting bike. The position checked is the one a
rider's game reports to the server about itself; what other riders draw comes from a second,
packed copy in the same message, which FrostServer does not read. And up to 9 faults in any
10 seconds go unpunished by design.

beta21g only; on another build it logs `not applied` and changes nothing.

## Physics profile

Each rider's game simulates its own bike, so a physics fix can only run in the rider's
FrostMod, and it is fair only when everyone on the server runs the same set. So the server
picks the set and every FrostMod on it applies exactly that set, and nothing on any server
that declares none.

```yaml
physics: 'aequa-0'       # the profile every rider's FrostMod applies here
require_physics: true    # refuse a rider whose FrostMod has not proven it
```

| Profile | Fixes |
|---|---|
| `aequa-0` | none: FrostMod is there and answers, the bike is stock |
| `aequa-1` | `barhold`: below 3 m/s the handlebars hold where the stick is instead of falling to full lock (fades out between 2.5 and 3.5 m/s) |
| `aequa-wet-0` | wet grip: a wet track is slippery. Set how wet with `wet:` and `puddles:` |

### A wet track

With `physics: 'aequa-wet-0'` the server also declares the track's state, and every rider's
tyres ride it:

```yaml
physics: 'aequa-wet-0'
wet: 0.8        # 0 dry .. 1 soaked: wet ground has less grip
puddles: 1      # 0 none .. 1 full: water stands in ruts dug deeper than 3 cm
```

- Wet ground has less grip; dirt loses more than hard ground.
- The line the riders wear in dries first, so it gets grip back as the race goes on.
- Water stands in the deeper ruts, and the deeper the water, the less grip.

The ruts are the game's own, synced to everyone, so every rider has the same puddles in the same
places. The two numbers are part of the proof: a rider who rides another wet level than the
server declared is not proven. They are read once, when the server starts.

A name FrostServer does not know is logged and dropped, and the server declares nothing.

How a rider's FrostMod and the server agree:

1. FrostMod asks the server it is joining, `GET /frostserver/physics/challenge`, and gets the
   profile name and a one-time nonce.
2. It applies that profile's fixes and no others. A profile it does not have, it does not
   apply and does not answer.
3. It answers with one datagram on the game's own connection: the nonce and a SHA-256 over
   the nonce, the profile and what the patched game code reads back. FrostServer takes that
   datagram before the game sees it, so it knows the answer came from that rider's
   connection, not just from their IP address.
4. When the rider's game has finished loading the session, before they are on the bike,
   FrostServer looks their connection up. With `require_physics: true` a rider with no fresh
   proof is refused there, the way the game refuses a rider itself: they see the game's
   "Data Mismatch" box and the server log says `Drop (Wrong Data)`. With `false` they ride
   on stock physics and `GET /frostserver/physics` lists them as not applied.

FrostMod repeats this every 15 seconds while it is on the server; a proof stands for 45.

**What this stops, and what it does not.** It stops a rider with no FrostMod, an old FrostMod
or the wrong profile, and a proof cannot be recorded and replayed. It does not stop a
determined cheat. The proof is not a signature: FrostMod is open source, so a modified client
can compute it without applying anything, and then rides on stock physics.

The gate needs beta21g. On another build FrostServer logs `[physics] gate not applied` and
refuses nobody.

Riders must be able to reach the API: `api_bind: '0.0.0.0'`. With the default `api_bind` no
FrostMod can learn or prove the profile, `require_physics: true` refuses every rider, and the
log says so. FrostMod asks on the server's game port, which is where the API is unless you
set `port:` or pin one in `api_bind`; leave both alone.

## Styled announcements

Every message a dedicated server sends in chat arrives in the same colour on every
player's screen, in the game's own font. That is decided by the receiving game, not by
the server, so there is nothing a server can put in a chat message that changes it.

So FrostServer does not send these as chat. It publishes them, FrostMod fetches them from
the server the player is already on, and FrostMod draws them itself — just above where the
game stacks its chat, in the colour you picked, with the animation you picked.

**What each kind of player sees.** A player running FrostMod sees your styled line. A
player without it sees nothing extra and loses nothing: ordinary server chat is untouched
and still arrives as it always did. So use ordinary chat for anything everyone must read,
and announcements for the things that are nicer in colour — the welcome, the rules, the
Discord, a warning before a session change.

### Writing them

Add an `announce:` list to `frostserver.yaml`:

```yaml
announce:
  - text: ':flag: Welcome to Frost MX - clean racing, no cutting'
    color: FF3B00
    style: pulse
    seconds: 8
    every: 300

  - text: ':clock: Qualifying starts on the hour'
    color: 7FD4FF
    style: rainbow
    seconds: 6

announce_session: true    # also say a line whenever the track changes
announce_token: ''        # see "Live announcements" below
```

| key | what it does |
|---|---|
| `text` | what to say. Cut at 160 characters. |
| `color` | `RRGGBB` hex. Default white. |
| `style` | `none`, `pulse` (brightness breathes), `fade` (alpha breathes) or `rainbow` (the colour runs along the line). Default `none`. |
| `seconds` | how long it stays on screen, 1–30. Default 8. |
| `every` | repeat every N seconds. Leave it out to say it once, when the server starts. |

Every line fades in and out whatever its style, so nothing pops on or off.

### Icons

These names draw a small symbol in the message's colour:

`:flag:` `:warn:` `:star:` `:clock:` `:trophy:` `:check:` `:cross:` `:bolt:` `:skull:`
`:heart:`

They are single-colour symbols, tinted to match the message — not colour emoji. A name
that is not on the list is left exactly as you typed it, so `2:30` stays `2:30`.

### Live announcements

Set `announce_token` to a password of at least 24 characters and you can send one right now,
from anywhere that can reach the server. A shorter token leaves the endpoint off (the log says
so), and an address that sends a few wrong tokens gets `429` for a growing while:

```
curl -X POST http://<server-ip>:54210/frostserver/announce \
  -H "Authorization: Bearer <your token>" \
  -H "Content-Type: application/json" \
  -d '{"text":":warn: Red flag - stop on track","color":"FF0000","style":"pulse","seconds":10}'
```

Left empty, the endpoint does not exist and returns `404` — which is also what it returns
to anyone probing for it. **It is a password on an open port; treat it like one.** Anyone
who has it can put words on your riders' screens.

### What players control

A rider can turn the overlay off entirely (FrostMod's F8 menu, "Server announcements"), and
that choice sticks. The position and FrostServer's API port are `servermsgy` and
`servermsgport` in `frostmod_radar.cfg`. Unset, FrostMod asks the server's game port, which
is where FrostServer listens. If you set `port:` in `frostserver.yaml`, riders must set
`servermsgport` to match — which is a good reason to leave the port alone.

## HTTP API (the contract)

All responses are JSON (except `/health`), `Access-Control-Allow-Origin: *`,
`Connection: close`. Everything is `GET` except the one authenticated `POST` below.

### `GET /frostserver/info`

The current map and its link. `currentMap` is `null` when no race/track is
active.

```jsonc
{
  "frostserver": "0.9.3",           // FrostServer version
  "name": "My MX Server",           // configured server name ("" if unset)
  "physics": "aequa-0",             // declared physics profile; null for stock physics
  "currentMap": {
    "name": "Red Bud 2024",         // track name as the server reports it
    "link": "https://mxb-mods.com/red-bud-2024/",
    "haveLink": true                // false + "link": null if no config entry matches
  }
}
```

When idle:

```json
{ "frostserver": "0.9.3", "name": "My MX Server", "physics": null, "currentMap": null }
```

### `GET /frostserver/physics/challenge`

What FrostMod asks when it joins. `404` when the server declares no profile.

```json
{ "profile": "aequa-0", "nonce": "6f6ef93696f5e55f28673f3ba843635c" }
```

A profile with wet grip also sends `"weather": "wet=0.80 puddles=1.00"`.

The nonce is good for one answer within 15 seconds.

### `GET /frostserver/physics`

Who is on the track and whether their FrostMod has proven the profile.

```jsonc
{
  "profile": "aequa-0",             // null when none is declared
  "require": true,                  // require_physics
  "gate": true,                     // false: this game build has no gate, nobody is refused or listed
  "refused": 3,                     // riders refused on joining since the server started
  "riders": [
    { "id": 11, "applied": true },  // the game's client id
    { "id": 12, "applied": false }
  ]
}
```

### `GET /frostserver/maps`

The full configured table — lets a client resolve *any* of the server's tracks,
not just the current one (e.g. to pre-download the rotation).

```json
{
  "maps": [
    { "name": "Red Bud 2024", "link": "https://mxb-mods.com/red-bud-2024/" },
    { "name": "Some MX Track", "link": "https://mxb-mods.com/some-mx-track/" }
  ]
}
```

### `GET /frostserver/messages?since=<seq>`

Announcements newer than `since` (omit it for everything the ring holds). `seq` at the top
level is the newest sequence the server has, so a client that has fallen behind can tell by
how much. The ring keeps the last 64; a client away longer than that misses the difference,
which is intended — an announcement is news, not a mailbox.

```json
{
  "seq": 12,
  "messages": [
    { "seq": 11, "text": ":flag: Welcome", "color": "FF3B00", "style": "pulse", "seconds": 8.00 },
    { "seq": 12, "text": "Qualifying in 5", "color": "7FD4FF", "style": "none", "seconds": 6.00 }
  ]
}
```

### `POST /frostserver/announce`

Publish one announcement now. Requires `Authorization: Bearer <announce_token>`; returns
`404` when no token is configured, `401` on a wrong one. The body is one message object —
`text` required, `color`, `style` and `seconds` optional and clamped the same way a
configured line is. Body cap 4 KB.

```json
{ "seq": 13 }
```

### `GET /frostserver/protection`

What this server's fixes have done, for MXB Servers and MXB App. `session` counts since the
server started, `total` since FrostServer first ran in this folder (`since`, unix seconds).
`on` is whether the fix is active on this server.

```json
{"frostserver":"0.52.0","startedAt":1794535445,"since":1794100000,"fixes":[
  {"id":"fair-send","name":"Distant riders kept visible","on":true,"session":412,"total":90311,"unit":"riders kept drawn"},
  {"id":"rejoin","name":"Riders who left removed from every screen","on":true,"session":3,"total":118,"unit":"departures cleaned up"},
  {"id":"rider-info","name":"Host crash when someone joins (+0x7A860)","on":true,"session":0,"total":2,"unit":"crashes stopped"}]}
```

Lifetime totals live beside the log, in `frostserver-protection-<game port>.json` (the plugin:
`frostserver-protection.json`).

### `GET /health`

`200 OK`, body `ok`. Liveness probe.

## How it fits the download flow

1. **Client** (FrostMod) sees a server running a track you don't have and calls
   `GET http://<server-ip>:<port>/frostserver/info`.
2. It reads `currentMap.link` and hands it to the MXB App via the `mxbapp://`
   deep link (`mxbapp://download?url=<link>`).
3. **MXB App** downloads + extracts the track into `mods/tracks`, then signals
   FrostMod (the existing `Local\FrostModReload` handshake) to **live-reload**.
4. The track appears in-game with no restart; you join the server.

Steps 2–4 are separate work items (MXB App deep link; client button + the
per-row server-IP RE). FrostServer (step 1) is the contract they build against.

## Why `RaceEvent` is reliable on a dedicated server (RE provenance)

Confirmed against the decompiled `mxbikes.exe` (image base `0x140000000`), so we
don't need a live server to trust the mechanism:

- **Correction (2026-11-24): a stock dedicated server does not load plugins.** The scan of
  `plugins\*.dlo` runs from the client's start-up (event 0); `-dedicated` runs the server
  start-up (event 45) instead, and a live 21e and 21f dedicated server had no `.dlo` loaded.
  What follows describes the loader and the dispatch once a plugin *is* loaded (in the game
  client, or put into the server by other means). The `.dlo` loader (`0x14012A4F0`,
  enumerated at `0x14012A9B7`) resolves exports by name and appends each plugin
  struct (stride `0x118`) to a global list — **base `0x565CC0`, count
  `0x565CB8`**. `RaceEvent` is stored at `plugin+0x68`.
- **The fan-out is unconditional.** Dispatcher `0x14012AE70` loops that list and
  calls `[plugin+0x68](data, size)` for every loaded plugin — no client/dedicated
  gate. It is invoked from the shared engine command bus (case `0x140127EA1`), the
  same bus that runs the dedicated path's content-scan / track-registry work, so
  it executes headless.
- **The `-dedicated` flag (`0x565E64`) gates only startup init**, never the
  plugin/race dispatch.
- **Track field:** `SPluginsRaceEvent_t.m_szTrackName` at `+0x68`
  (event `m_iType == 6`), struct size `0xD0` (208).

One link — the server session object's vtable call at `0x14028FF81` that posts the
race-event command onto that bus — is assigned at runtime and can't be read
statically, but it lives in the server/session module and passes the RaceEvent
type, feeding the proven dispatcher. FrostServer's diagnostic callbacks
(`EventInit`/`RaceSession`/`RaceAddEntry` + the raw ASCII-field dump) confirm this
last inch on the first real dedicated-server run.

## Build

Built by the FrostMod CMake project alongside the client:

```
cmake -B build -A x64
cmake --build build --config Release
```

Outputs `dinput8.dll` (FrostServer for a dedicated server), `frostserver.dll` + `frostserver.dlo` (the plugin) and `frostserver.exe`
(standalone tester) to `build\bin`.
