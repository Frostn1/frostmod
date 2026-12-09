# Linen MX Bikes server

This sets up an MX Bikes dedicated server with every Linen server fix switched on. You run one
file, answer a few questions, and get a server folder with a `start.bat` in it.

Players don't install anything to join. The fixes are all on the server.

## What you need

- A Windows PC that stays on while people ride.
- Steam, installed and signed in to an account that owns MX Bikes, with MX Bikes installed.
  Steam has to be running whenever the server runs.
- About 3 GB of free disk space for the server folder.
- `FrostServerSetupFix.zip` from
  [the latest release](https://github.com/Frostn1/frostmod/releases/latest), unzipped
  anywhere. Keep its files together: setup checks `dinput8.dll` against `dinput8.dll.sha256`
  from the same zip and stops if they don't match.

## Set it up

1. Open the unzipped folder and double-click **`setup.bat`**.
2. Answer the questions. Press Enter to take the answer shown in brackets.

   | Question | What to put |
   |---|---|
   | MX Bikes install folder | Usually found for you. Otherwise the folder that has `mxbikes.exe` in it. |
   | Server folder | Where the server goes, for example `C:\LinenServer`. It must not be inside your MX Bikes folder. |
   | Server name | What riders see in the server list. |
   | Track | The track's folder name. `club` is a stock track that always works. |
   | Max players | 1 to 50. |
   | Password | Leave it empty for an open server. Up to 31 characters. |
   | Game port | Leave it at 54210 unless you run more than one server. |
   | Start when you sign in? | Say yes if the server should start on its own every time you sign in to Windows. |
   | Firewall rules? | See [Let riders in](#let-riders-in). |

3. At the end it prints the server's details and the address to join.

Your MX Bikes folder is never changed. Setup copies what the server needs into the server
folder and works only there.

## Start the server

Make sure Steam is running, then double-click **`start.bat`** in the server folder.

To stop it, close the server's window, or end `mxbikes.exe` in Task Manager.

## Check that it worked

After the first start, open these two files in the server folder:

- **`serverlog.txt`** should show your server name and your max players. If it says
  `dedicatedSession` instead, the server didn't pick up your settings. Please tell us.
- **`setupfix.log`** lists each fix with `on`. A fix that says `not applied` doesn't match your
  game version. The server still runs normally, just without that fix.

## Let riders in

Riders on other PCs need two ports open:

- **UDP 54210** (or the game port you chose). This is the game itself.
- **TCP 54210**, the FrostServer port (`port:` in `frostserver.yaml`). Riders running the game
  integration use it for track downloads and server announcements. The server works without
  it. It is TCP and the game is UDP, so both can use 54210.

**Windows Firewall.** Setup asks once if it should add the two rules. Only answer yes if you
want them. Windows then asks for admin permission. If you say no, Windows may ask you on the
first start instead. Answer that with **Allow** if you want riders from other PCs to connect.

**Router.** For riders outside your home network, forward the same ports on your router to this
PC. Then they join with your public IP address and the game port. Search "what is my IP" to
find your public IP.

## Change the settings later

- **Name, track, players, password:** open a command prompt in the unzipped folder and run
  `setup.bat -Rewrite`. It asks every question again and rewrites the server's settings.
  Note that `-Rewrite` also resets `frostserver.yaml`, so copy out any track links you added.
- You can also edit **`server.ini`** in the server folder with Notepad, then restart the server.
- **The fixes and track download links** are in **`frostserver.yaml`**. Each fix is a line that
  says `true`. Change it to `false` to switch that fix off. Restart the server after any change.

## After a game update

Run `setup.bat` again with the same server folder. It copies the updated game files and keeps
your `server.ini` and `frostserver.yaml` as they are.

## What the fixes do

All of them are on by default:

- **Distant riders stay visible.** On a full gate, riders far away stop vanishing from screens.
- **Riders who leave are removed.** No frozen bike left on track, no double rider after a rejoin.
- **Join crash guard.** Stops a server crash that can happen when someone joins.
- **Bike setup ban fix.** On beta21f the server banned every rider for "Cheat - Bike Setup".
  This stops that ban for valid setups. Real setup cheats are still banned.

The details are in [docs/FROSTSERVER.md](docs/FROSTSERVER.md).

## Remove it

Delete the server folder. If you said yes to starting with Windows, open Task Scheduler and
delete **Linen MX Bikes server**. If you added firewall rules, delete the two rules starting
with **Linen** in Windows Defender Firewall, under Inbound Rules.
