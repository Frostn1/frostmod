<#
Sets up an Aequa MX Bikes dedicated server: a stock PiBoSo server with FrostServer's dinput8.dll.
See README-AEQUA-SERVER.md. Runs on Windows PowerShell 5.1; setup.bat starts it.

Every value can be passed as a parameter; anything left out is asked for, or with -NoPrompt
takes its default. Running it again after a game update refreshes the game files and keeps
server.ini and frostserver.yaml as they are. Settings passed as parameters, or -Rewrite, write
server.ini again; frostserver.yaml (and the maps list in it) is only replaced with -Rewrite.
#>
param(
    [string]$InstallPath,
    [string]$ServerPath,
    [string]$Name,
    [string]$Track,
    [int]$MaxPlayers,
    [string]$Password,
    [int]$Port,
    [int]$ApiPort = 54210,
    [string]$Dll = (Join-Path $PSScriptRoot 'dinput8.dll'),
    [ValidateSet('ask', 'none', 'task')][string]$Autostart = 'ask',
    [ValidateSet('ask', 'yes', 'no')][string]$Firewall = 'ask',
    [switch]$NoPrompt,
    [switch]$Rewrite
)
$ErrorActionPreference = 'Stop'

# The only files a dedicated server needs from the install. Everything else there is the
# player's: plugins, ReShade (opengl32.dll), logs, their own dinput8.dll.
$GameFiles = @('mxbikes.exe', 'steam_appid.txt', 'core.ini', 'mxbikes.ini',
               'steam_api64.dll', 'soft_oal.dll', 'oculus.dll', 'openvr.dll', 'openvr_api.dll')

function Ask([string]$prompt, $default) {
    if ($NoPrompt) { return $default }
    $a = Read-Host "$prompt [$default]"
    if ([string]::IsNullOrWhiteSpace($a)) { return $default }
    return $a.Trim()
}

function Test-Inside([string]$path, [string]$dir) {
    $p = [IO.Path]::GetFullPath($path).TrimEnd('\') + '\'
    $d = [IO.Path]::GetFullPath($dir).TrimEnd('\') + '\'
    return $p.StartsWith($d, [StringComparison]::OrdinalIgnoreCase)
}

function Find-Install {
    $roots = @()
    $steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
    if ($steam) {
        $roots += $steam
        $vdf = Join-Path $steam 'steamapps\libraryfolders.vdf'
        if (Test-Path $vdf) {
            foreach ($m in [regex]::Matches((Get-Content $vdf -Raw), '"path"\s+"([^"]+)"')) {
                $roots += $m.Groups[1].Value -replace '\\\\', '\'
            }
        }
    }
    $roots += "${env:ProgramFiles(x86)}\Steam"
    foreach ($r in $roots) {
        $p = Join-Path $r 'steamapps\common\MX Bikes'
        if (Test-Path (Join-Path $p 'mxbikes.exe')) { return (Resolve-Path $p).Path }
    }
    return $null
}

# server.ini and start.bat are read by the game and cmd, so they are written as plain ASCII,
# no BOM (5.1's Set-Content -Encoding UTF8 adds one).
function Write-Ascii([string]$path, [string[]]$lines) {
    [IO.File]::WriteAllText($path, ($lines -join "`r`n") + "`r`n", [Text.Encoding]::ASCII)
}

function Assert-Text([string]$what, [string]$value, [int]$max) {
    if ($value.Length -gt $max) { throw "$what is longer than $max characters." }
    if ($value -notmatch '^[\x20-\x7E]*$' -or $value -match '[;=''"]') {
        throw "$what may only use plain letters, digits, spaces and punctuation, without ; = ' or `"."
    }
}

# ---- where things are ----
if (-not $InstallPath) {
    $found = Find-Install
    $InstallPath = Ask 'MX Bikes install folder' $found
}
if (-not $InstallPath -or -not (Test-Path (Join-Path $InstallPath 'mxbikes.exe'))) {
    throw "No mxbikes.exe in '$InstallPath'. Pass -InstallPath with your MX Bikes folder."
}
$InstallPath = (Resolve-Path $InstallPath).Path

if (-not $ServerPath) { $ServerPath = Ask 'Server folder (created if missing)' 'C:\AequaServer' }
$ServerPath = [IO.Path]::GetFullPath($ServerPath)
if ((Test-Inside $ServerPath $InstallPath) -or (Test-Inside $InstallPath $ServerPath)) {
    throw "The server folder must be outside the game folder ($InstallPath), and not contain it."
}
if (-not (Test-Path $Dll)) {
    throw "dinput8.dll not found at $Dll. It comes in FrostServerSetupFix.zip from https://github.com/Frostn1/frostmod/releases/latest"
}
# The release build writes dinput8.dll.sha256 from the signed dll it packages.
$sumFile = "$Dll.sha256"
if (-not (Test-Path $sumFile)) { throw "$sumFile is missing. Use the files from one FrostServerSetupFix.zip together." }
$want = ((Get-Content $sumFile -Raw).Trim() -split '\s+')[0]
if ((Get-FileHash $Dll -Algorithm SHA256).Hash -ne $want) {
    throw "dinput8.dll does not match $sumFile. Download FrostServerSetupFix.zip again."
}

# ---- settings ----
$serverIni = Join-Path $ServerPath 'server.ini'
$yaml = Join-Path $ServerPath 'frostserver.yaml'
$given = @('Name', 'Track', 'MaxPlayers', 'Password', 'Port') | Where-Object { $PSBoundParameters.ContainsKey($_) }
$keepIni = (Test-Path $serverIni) -and -not $Rewrite -and -not $given
if (-not $keepIni) {
    if (-not $PSBoundParameters.ContainsKey('Name')) { $Name = Ask 'Server name' 'Aequa MX Server' }
    if (-not $PSBoundParameters.ContainsKey('Track')) { $Track = Ask 'Track (folder name of the track)' 'club' }
    if (-not $PSBoundParameters.ContainsKey('MaxPlayers')) { $MaxPlayers = [int](Ask 'Max players (1-50)' 20) }
    if (-not $PSBoundParameters.ContainsKey('Password')) { $Password = Ask 'Password (empty = open server)' '' }
    if (-not $PSBoundParameters.ContainsKey('Port')) { $Port = [int](Ask 'Game port (UDP)' 54210) }
    Assert-Text 'Server name' $Name 63
    Assert-Text 'Track' $Track 99
    Assert-Text 'Password' $Password 31
    if ($MaxPlayers -lt 1 -or $MaxPlayers -gt 50) { throw 'Max players must be 1 to 50.' }
} else {
    Write-Host "Keeping the existing $serverIni (pass -Rewrite to replace it)."
    $old = Join-Path $ServerPath 'start.bat'
    $Port = 54210
    if ((Test-Path $old) -and ((Get-Content $old -Raw) -match '-dedicated (\d+)')) { $Port = [int]$Matches[1] }
}
if ($Port -lt 1 -or $Port -gt 65535) { throw 'The game port must be 1 to 65535.' }

# ---- game files ----
New-Item -ItemType Directory -Force $ServerPath | Out-Null
$copy = @($GameFiles) + @(Get-ChildItem $InstallPath -Filter *.pkz -File | ForEach-Object Name)
foreach ($f in $copy) {
    $src = Join-Path $InstallPath $f
    $dst = Join-Path $ServerPath $f
    if (-not (Test-Path $src)) { Write-Warning "not in the install, skipped: $f"; continue }
    $s = Get-Item $src
    $d = Get-Item $dst -ErrorAction SilentlyContinue
    if ($d -and $d.Length -eq $s.Length -and $d.LastWriteTimeUtc -eq $s.LastWriteTimeUtc) { continue }
    Write-Host "copying $f ($([math]::Round($s.Length / 1MB)) MB)"
    Copy-Item $src $dst -Force
}
Copy-Item $Dll (Join-Path $ServerPath 'dinput8.dll') -Force

# ---- config ----
if (-not $keepIni) {
    Write-Ascii $serverIni @(
        '[connection]'
        "name=$Name"
        "password=$Password"
        "maxclient=$MaxPlayers"
        ''
        '[event]'
        "track=$Track"
        ''
        '[log]'
        'file=serverlog.txt'
    )
}
# The first line must stay "# frostserver v1": FrostServer rewrites a file without it.
if (-not (Test-Path $yaml) -or $Rewrite) {
    $yName = if ($Name) { $Name } else { 'Aequa MX Server' }
    Write-Ascii $yaml @(
        '# frostserver v1'
        "port: $ApiPort"
        "name: '$yName'"
        ''
        '# Every fix is on. false leaves that part of the server as PiBoSo ships it.'
        'fair_send: true'
        'fair_send_ticks: 9'
        'rejoin_fix: true'
        'crash_guards: true'
        'setup_guard: true'
        "physics: ''"
        ''
        '# Track name -> mxb-mods.com page, so riders without the track can fetch it.'
        'maps:'
        ''
        'announce:'
        ''
        'announce_session: false'
        "announce_token: ''"
    )
}
Write-Ascii (Join-Path $ServerPath 'start.bat') @(
    '@echo off'
    'rem Starts the Aequa MX Bikes server. Steam must be running and signed in.'
    'cd /d "%~dp0"'
    'tasklist /fi "imagename eq steam.exe" | find /i "steam.exe" >nul || echo Steam is not running. Start Steam and sign in first.'
    # -set params names the settings file; a relative name is read from the folder the server
    # starts in, which the cd above makes the server folder.
    "start `"`" mxbikes.exe -dedicated $Port -set params server.ini"
)

# ---- start with Windows ----
$startBat = Join-Path $ServerPath 'start.bat'
$taskName = 'Aequa MX Bikes server'
if ($Autostart -eq 'ask') {
    $a = Ask 'Start the server when you sign in to Windows? (y/N)' 'N'
    $Autostart = if ($a -match '^[yY]') { 'task' } else { 'none' }
}
if ($Autostart -eq 'task') {
    # A logon task, not a service: the game needs Steam running in the signed-in session.
    $action = New-ScheduledTaskAction -Execute $startBat -WorkingDirectory $ServerPath
    $trigger = New-ScheduledTaskTrigger -AtLogOn -User "$env:USERDOMAIN\$env:USERNAME"
    $trigger.Delay = 'PT1M'
    Register-ScheduledTask -TaskName $taskName -Action $action -Trigger $trigger -Force | Out-Null
    Write-Host "Scheduled task '$taskName' starts the server 1 minute after you sign in."
}

# ---- firewall ----
if ($Firewall -eq 'ask') {
    Write-Host ''
    Write-Host "Riders on other PCs need Windows Firewall to let in UDP $Port (game) and TCP $ApiPort (FrostServer)."
    $a = Ask 'Add those two firewall rules now? Windows will ask for admin. (y/N)' 'N'
    $Firewall = if ($a -match '^[yY]') { 'yes' } else { 'no' }
}
if ($Firewall -eq 'yes') {
    $exe = Join-Path $ServerPath 'mxbikes.exe'
    $cmd = "New-NetFirewallRule -DisplayName 'Aequa MX Bikes server (UDP $Port)' -Direction Inbound -Program '$exe' -Protocol UDP -LocalPort $Port -Action Allow | Out-Null; " +
           "New-NetFirewallRule -DisplayName 'Aequa FrostServer API (TCP $ApiPort)' -Direction Inbound -Program '$exe' -Protocol TCP -LocalPort $ApiPort -Action Allow | Out-Null"
    $p = Start-Process powershell -Verb RunAs -Wait -PassThru -ArgumentList '-NoProfile', '-Command', $cmd
    if ($p.ExitCode -eq 0) { Write-Host 'Firewall rules added.' } else { Write-Warning 'Firewall rules were not added.' }
}

# ---- join info ----
$ips = @(Get-NetIPConfiguration -ErrorAction SilentlyContinue | Where-Object { $_.IPv4DefaultGateway } |
         ForEach-Object { $_.IPv4Address.IPAddress })
Write-Host ''
Write-Host '================ Aequa server ready ================'
Write-Host "Folder:      $ServerPath"
Write-Host "Start it:    double-click start.bat (Steam must be running)"
if (-not $keepIni) {
    Write-Host "Name:        $Name"
    Write-Host "Track:       $Track"
    Write-Host "Max players: $MaxPlayers"
    Write-Host "Password:    $(if ($Password) { $Password } else { '(none)' })"
}
Write-Host "Game port:   UDP $Port      FrostServer API: TCP $ApiPort"
foreach ($ip in $ips) { Write-Host "Same network: join $($ip):$Port" }
Write-Host "From the internet: join <your public IP>:$Port after forwarding UDP $Port (and TCP $ApiPort) on your router."
Write-Host "Check it worked: setupfix.log in the server folder lists each fix as 'on'."
