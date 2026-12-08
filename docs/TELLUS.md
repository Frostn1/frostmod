# Tellus: ruts you can see

MX Bikes already digs the track as you ride: the wheels cut ruts, the bike rides in them, and on
a server everyone rides the same ground. Tellus makes those ruts look like ruts. Trench walls
catch the sun on one side and fall into shade on the other, the dirt in the rut is dark and
churned, the line you ride is packed, and the ground nobody has touched stays as it was.

It changes how the ground looks, nothing else. The ruts are the game's own, so they feel the same
with Tellus on or off, and online play is the same.

## Install

Put `tellus64.dlo` into `<MX Bikes>\plugins\` and start the game. MXB App can install it for you
from its plugin list.

To remove it, delete `tellus64.dlo`, `tellus.ini`, `tellus.log` and the `tellus_data` folder from
`plugins`.

## In the game

Press **F6** on track to open the Tellus menu. Up and Down pick a row, Left and Right change it,
F6 closes it.

| Row | What it does |
|---|---|
| Rut shading | On, or Off to see the game's own ground. Takes effect at once. |
| Rut depth (next session) | How hard the wheels dig in Testing: the game's own deformation setting, from 0.08x (the game's default) to 3x. It applies from the next Testing session. Online, the server sets it. |
| Keep ruts between sessions | On: a track keeps the ruts you rode into it, session after session. Off: every session starts on a fresh track. |

The menu saves to `tellus.ini` beside the plugin (`show=` and `keep=`) and the rut depth to your
profile, where the game keeps it.

## Good to know

- Ruts only show where the ground has been dug. On a fresh track in Testing at the game's
  default depth they stay shallow; turn the depth up or ride a track for a while to see them.
- Tellus works on any track and checks the game version it runs on. On a version it doesn't
  know, it turns itself off and the game looks as it always did. `tellus.log` says why.
- Tellus can run alongside FrostMod and other plugins.
