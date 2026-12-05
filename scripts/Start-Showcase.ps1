<#
.SYNOPSIS
    Start a showcase scene for recording, or all of them one after another (owner, 2026-11-01: "with obs i want to
    record a scene of the new features ... make it full screen native resolution", "i want one go").
.DESCRIPTION
    Each scene is a mission whose own camera runs as soon as it starts (content/feature-reel, made by
    scripts/default-content/generate_showcase.py, which this runs first): start OBS recording, then this. The game is
    the one in the game folder (what Deploy.ps1 installed), fullscreen at the desktop's resolution. Alt+F4 ends a scene.

      showroom   the new T-72, M60, A-10 and rifles close up
      obstacles  the T-72 and the M60 over concrete blocks and steel pipes
      tanks      four M60s against four T-72s across Everon's airfield
      planes     A-10s striking an armoured column; barrel rolls, the cockpit, the canopy's glass, a bomb barrage
      infantry   M16s against AK-47s: behind a rifleman, his eyes, his iron sights, and back out
      assault    soldiers running across a field under mortars and A-10 strafing runs
      ship       the New Jersey and the Kirov shelling the coast, PBR gunboats running inshore
      fire-day   the smoke session's explosion and smoke test (two 120 mm salvos) at 10:00
      fire-night the same at 20:00: the fire lighting the field, the shake, the debris
      barrage    a barrage at night: the tanks' lights, burning wrecks, the camera shaking
      closeups   the tanks and the A-10 close up, each shot once (about 2 minutes), then black

    -All plays them all in that order, each for its time in $Durations (one loop of its camera, a little more), then
    closes it and starts the next: about 30 minutes in one go. Each start shows the game's loading for ~15 s between
    scenes -- to cut. -Minutes sets one time for every scene instead.
.EXAMPLE
    .\scripts\Start-Showcase.ps1 tanks
.EXAMPLE
    .\scripts\Start-Showcase.ps1 -All
.EXAMPLE
    .\scripts\Start-Showcase.ps1 planes -Windowed     # 1280x720 in a window, to look before recording
#>
param(
    [Parameter(Position = 0)]
    [ValidateSet('showroom', 'tanks', 'planes', 'obstacles', 'infantry', 'assault', 'barrage', 'ship', 'fire-day', 'fire-night', 'closeups')]
    [string]$Scene,
    [switch]$All,
    [double]$Minutes = 0,       # -All: every scene this long (0: each its own, $Durations)
    [string]$GameDir = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault',
    [string]$Exe = '',          # default: the game folder's OpenPoseidon.exe
    [string]$Python = 'python',
    [switch]$Windowed,
    [switch]$Wait               # return only when the game has closed
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (!$Exe) { $Exe = Join-Path $GameDir 'OpenPoseidon.exe' }
if (!(Test-Path -LiteralPath $Exe)) { throw "Not found: $Exe" }
if (!$All -and !$Scene) { throw 'Name a scene, or -All' }
& $Python (Join-Path $PSScriptRoot 'default-content/generate_showcase.py')
if ($LASTEXITCODE -ne 0) { throw 'generate_showcase.py failed' }

# -All: the order and each scene's minutes (one loop of its camera and a little more)
$Order = @('showroom', 'obstacles', 'tanks', 'planes', 'infantry', 'assault', 'ship', 'fire-day', 'fire-night', 'barrage')
$Durations = @{ 'showroom' = 3.0; 'obstacles' = 3.0; 'tanks' = 3.5; 'planes' = 3.5; 'infantry' = 3.0; 'assault' = 3.0;
    'ship' = 3.5; 'fire-day' = 2.0; 'fire-night' = 2.0; 'barrage' = 2.5 }

function Start-Scene([string]$name) {
    $mission = Join-Path $root "content\feature-reel\$name.Eden"
    $gameArgs = @('-C', ('"' + $GameDir + '"'), '--render=wgpu', '--test-mission', ('"' + $mission + '"'))
    if ($Windowed) {
        $gameArgs += @('--window', '--width', '1280', '--height', '720')
    } else {
        Add-Type -AssemblyName System.Windows.Forms
        $screen = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
        $gameArgs += @('--width', "$($screen.Width)", '--height', "$($screen.Height)")
    }
    $log = Join-Path $root "build\showcase\$name"
    New-Item -ItemType Directory -Force $log | Out-Null
    $gameArgs += @('--log-file', ('"' + (Join-Path $log 'cwr.log') + '"'))
    # -Exe from a build: its own feature packs where they differ from the game folder's, mounted with --mod as
    # Test-ConquestFeatures does -- else the build's exe loads the game folder's older packs (owner, 2026-11-02, a
    # recording from the build showing the old A-10: "rockets are again not attached!!!")
    $bin = Split-Path $Exe
    if ((Resolve-Path -LiteralPath $bin).Path -ne (Resolve-Path -LiteralPath $GameDir).Path) {
        $packs = @(Get-ChildItem -LiteralPath (Join-Path $bin 'assets/Mods') -Directory -Filter '@OP_*' -ErrorAction SilentlyContinue |
            Where-Object {
                $installed = Join-Path $GameDir ('assets/Mods/' + $_.Name + '/AddOns')
                if (!(Test-Path -LiteralPath $installed)) { return $true }
                foreach ($f in Get-ChildItem -LiteralPath (Join-Path $_.FullName 'AddOns') -File) {
                    $other = Join-Path $installed $f.Name
                    if (!(Test-Path -LiteralPath $other) -or (Get-Item -LiteralPath $other).Length -ne $f.Length -or
                        (Get-FileHash -LiteralPath $other).Hash -ne (Get-FileHash -LiteralPath $f.FullName).Hash) { return $true }
                }
                $false
            } | ForEach-Object { $_.FullName })
        if ($packs.Count -gt 0) {
            Write-Host ('From the build: ' + (($packs | ForEach-Object { Split-Path $_ -Leaf }) -join ', '))
            $gameArgs += @('--mod', ('"' + ($packs -join ';') + '"'))
        }
    }
    # the fire scenes keep the smoke test's wind (Capture-FireBarrage.ps1): 3 m/s from the east, so the smoke leans the same
    if ($name -like 'fire-*') { $env:POSEIDON_WIND_OVERRIDE = '3 90 0' } else { Remove-Item Env:POSEIDON_WIND_OVERRIDE -ErrorAction SilentlyContinue }
    Write-Host "Showcase '$name': $Exe"
    # (detached, its streams to files: the renderer panics on a closed console pipe)
    $p = Start-Process -FilePath $Exe -ArgumentList $gameArgs -WorkingDirectory (Split-Path $Exe) -PassThru `
        -RedirectStandardOutput (Join-Path $log 'out.txt') -RedirectStandardError (Join-Path $log 'err.txt')
    Write-Host "Started (pid $($p.Id))."
    Hide-Pointer
    return $p
}

# the mouse pointer out of the picture (owner, 2026-11-01: "is there no way to run it so my mouse cursor is not in the
# way?"): onto another screen if there is one, else the primary's bottom-right corner; again once the game's window is
# up, since it may centre the pointer when it opens
function Hide-Pointer {
    if ($Windowed) { return }
    Add-Type -AssemblyName System.Windows.Forms
    $other = [System.Windows.Forms.Screen]::AllScreens | Where-Object { !$_.Primary } | Select-Object -First 1
    $at = if ($other) { $other.Bounds } else { $null }
    $pt = if ($at) { New-Object System.Drawing.Point(($at.X + [int]($at.Width / 2)), ($at.Y + [int]($at.Height / 2))) }
          else { $b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds; New-Object System.Drawing.Point(($b.Right - 1), ($b.Bottom - 1)) }
    foreach ($k in 1..8) {
        [System.Windows.Forms.Cursor]::Position = $pt
        Start-Sleep -Seconds 2
    }
}

if ($All) {
    foreach ($name in $Order) {
        $p = Start-Scene $name
        $run = if ($Minutes -gt 0) { $Minutes } else { $Durations[$name] }
        # (its time from the start, the ~15 s of loading included; closed early if the window is shut)
        $null = $p.WaitForExit([int](($run * 60 + 15) * 1000))
        if (!$p.HasExited) { $p | Stop-Process -Force; $p.WaitForExit(15000) | Out-Null }
        Start-Sleep -Seconds 2
    }
    Write-Host 'All scenes played.'
    return
}
$p = Start-Scene $Scene
Write-Host 'Alt+F4 ends it.'
if ($Wait) { $p.WaitForExit() }
