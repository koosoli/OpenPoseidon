<#
.SYNOPSIS
    Interaction prompt evidence run: walk up to a parked jeep, the prompt names the main action
    (Get in Jeep as Driver), press F, read back that the player is the driver. Real key input through
    the harness. Runs the worktree's dist build against the game data (nothing is deployed) with
    POSEIDON_INTERACT_PROMPT=1; takes the game lock itself when LOCK_OWNER is not set.
#>
param(
    [string]$GameDir = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault',
    [string]$Bin = '',
    [string]$OutDir = '',
    [switch]$Visible
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (!$env:LOCK_OWNER) {
    $shellExe = Join-Path $PSHOME 'powershell.exe'
    $argv = @((Join-Path $PSScriptRoot 'with-game-lock.sh'), $shellExe.Replace('\', '/'), '-NoProfile', '-File', $PSCommandPath, '-GameDir', $GameDir)
    if ($Bin) { $argv += @('-Bin', $Bin) }
    if ($OutDir) { $argv += @('-OutDir', $OutDir) }
    if ($Visible) { $argv += '-Visible' }
    $env:LOCK_OWNER = 'interact prompt capture'
    try { & 'C:\Program Files\Git\bin\bash.exe' @argv; if ($LASTEXITCODE) { throw "Capture exited $LASTEXITCODE" } }
    finally { Remove-Item Env:LOCK_OWNER }
    return
}
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) { throw 'Game already running' }
if (!$OutDir) { $OutDir = Join-Path $root ('build/interact-runs/' + (Get-Date -Format yyyyMMdd-HHmmss)) }
$out = $OutDir
New-Item -ItemType Directory -Force $out | Out-Null
if (!$Bin) { $Bin = Join-Path $root 'dist/x64-win-rwdi' }
$exe = Join-Path $Bin 'OpenPoseidon.exe'
if (!(Test-Path $exe)) { throw "Missing build: $exe" }
$env:POSEIDON_USER_DIR = Join-Path $out 'user'
$env:POSEIDON_INTERACT_PROMPT = '1'
New-Item -ItemType Directory -Force $env:POSEIDON_USER_DIR | Out-Null
[IO.File]::WriteAllLines((Join-Path $env:POSEIDON_USER_DIR 'graphics.cfg'), @('qualityPreset=3;', 'dlssMode=0;', 'vsync=0;', 'fpsCap=60;'))
$mission = Join-Path $root 'tests/perf/missions/interact_prompt.Intro'
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
$log = Join-Path $out 'engine.log'
$gameArgs = @('-C', ('"' + $GameDir + '"'), '--render=wgpu', '--window', '--no-dev', '--width', '1280', '--height', '720', '--harness', "$port", '--test-mission', ('"' + $mission + '"'), '--log-file', ('"' + $log + '"'))
$style = 'Hidden'
if ($Visible) { $style = 'Normal' }
$p = Start-Process -FilePath $exe -ArgumentList $gameArgs -WorkingDirectory $Bin -PassThru -WindowStyle $style `
    -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError (Join-Path $out 'stderr.txt')
$null = $p.Handle
$result = Join-Path $out 'result.txt'
try {
    $client = [Net.Sockets.TcpClient]::new()
    $deadline = [DateTime]::UtcNow.AddSeconds(90)
    while (!$client.Connected) {
        try { $client.Connect('127.0.0.1', $port) } catch {
            if ($p.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw }
            Start-Sleep -Milliseconds 250
        }
    }
    $stream = $client.GetStream(); $stream.ReadTimeout = 30000
    $reader = [IO.StreamReader]::new($stream)
    $writer = [IO.StreamWriter]::new($stream, [Text.UTF8Encoding]::new($false)); $writer.AutoFlush = $true
    function Send($command) {
        $writer.WriteLine(($command | ConvertTo-Json -Compress))
        do { $line = $reader.ReadLine(); if ($null -eq $line) { throw 'Harness closed' }; $r = $line | ConvertFrom-Json } while ($null -eq $r.ok)
        if (!$r.ok) { throw $line }
        return $r
    }
    function Note($text) { Write-Output $text; Add-Content -LiteralPath $result -Value $text }
    function Eval($code) { return (Send @{cmd = 'eval'; code = $code }).result }
    function Shot($name) { $null = Send @{cmd = 'screenshot'; path = (Join-Path $out ($name + '.png')) }; Start-Sleep -Milliseconds 400 }
    function Hold($sc) { $null = Send @{cmd = 'key'; sc = $sc; hold = $true } }
    function Release($sc) { $null = Send @{cmd = 'key_up'; sc = $sc } }
    function Mouse($dx, $dy) { $null = Send @{cmd = 'mouse_motion'; dx = $dx; dy = $dy }; Start-Sleep -Milliseconds 350 }
    function Click() {
        $null = Send @{cmd = 'mouse_button'; button = 1; down = $true }; Start-Sleep -Milliseconds 120
        $null = Send @{cmd = 'mouse_button'; button = 1; down = $false }; Start-Sleep -Milliseconds 350
    }
    $F = 9  # SDL_SCANCODE_F
    $W = 26 # SDL_SCANCODE_W

    Start-Sleep -Seconds 15
    Note ('player in jeep before: ' + (Eval 'vehicle ipPlayer == ipJeep'))
    Shot '01_before'
    # walk to the jeep
    Hold $W; Start-Sleep -Milliseconds 900; Release $W; Start-Sleep -Milliseconds 700
    Note ('distance to jeep: ' + (Eval 'ipPlayer distance ipJeep'))
    Shot '02_prompt'
    # F
    Hold $F; Start-Sleep -Milliseconds 150; Release $F
    Start-Sleep -Seconds 4
    Shot '03_after_f'
    Note ('player in jeep after F: ' + (Eval 'vehicle ipPlayer == ipJeep'))
    Note ('driver is player: ' + (Eval 'driver ipJeep == ipPlayer'))
    Note 'done'
}
finally {
    if ($p -and !$p.HasExited) { Stop-Process -Id $p.Id -Force }
}
