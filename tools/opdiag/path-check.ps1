# Pathfinding check (Claude, 19 Nov 2026 - Dec: "soldier pathfinding like cry of fear stuff but improved for our 63unit
# tests"): the army mission (missions\make_army.py - by default 63 groups of 12, 756 soldiers, sent 4.5 km north
# across Everon through its fields and forests) run with the Diag exe; every 10 s the harness's diag_pathstats tallies
# every AI unit: how many want to move, are moving, are stuck now (wanting to move but under 0.3 m in -StuckSec) or
# were ever, spun on the spot; the distance still to go against the start (share made good); and the worst units with
# where they are, their path, state and move.  The overlay labels stuck units (STUCK / SPIN) in the pictures.
#
#   .\path-check.ps1                          63 x 12 for 90 s
#   .\path-check.ps1 -Groups 16 -Seconds 60   smaller
#   .\path-check.ps1 -Mass                    the shoulder-to-shoulder block (each man doMove'd 1 km north)
#   .\path-check.ps1 -StuckSec 8 -Worst 25
#
# Prints a line per sample and the worst units at the end.  Pictures, responses.jsonl, logs: <game>\_mw\shots-<Label>\.
param([string]$Label = 'path', [double]$Seconds = 90, [int]$Groups = 63, [int]$PerGroup = 12, [switch]$Mass,
      [double]$StuckSec = 5, [int]$Worst = 15, [string]$GameDir = 'G:\CWA-OLI')
$ErrorActionPreference = 'Continue'
$here = $PSScriptRoot
if (Get-Process -Name 'OpenPoseidon','PoseidonGame' -ErrorAction SilentlyContinue) { Write-Host 'The game is running: close it first.'; exit 3 }
$mission = Join-Path $env:TEMP ("mwpath{0}x{1}{2}.eden" -f $Groups, $PerGroup, $(if ($Mass) { 'mass' } else { '' }))
if ($Mass) { & python (Join-Path $here 'missions\make_army.py') $Groups $PerGroup $mission mass | Out-Null }
else { & python (Join-Path $here 'missions\make_army.py') $Groups $PerGroup $mission | Out-Null }

$steps = @(@{ t = 0.3; exec = 'triSetFilmLook 0; mwArmyAway = 0; mwArmyClose = 0' },
           @{ t = 0.5; cmd = @{ cmd = 'diag_stuck'; sec = $StuckSec } },
           @{ t = 0.6; cmd = @{ cmd = 'diag_draw'; on = $true } },
           @{ t = 1.0; cmd = @{ cmd = 'diag_pathstats'; worst = $Worst } })
for ($t = 10; $t -le $Seconds; $t += 10) { $steps += @{ t = $t; cmd = @{ cmd = 'diag_pathstats'; worst = $Worst } } }
foreach ($t in @(20, [math]::Round($Seconds / 2), $Seconds - 3)) { $steps += @{ t = $t; shot = ('path_{0:000}' -f $t) } }
$stepFile = Join-Path $env:TEMP "path-steps-$Label.json"
($steps | ConvertTo-Json -Depth 5) | Set-Content -Path $stepFile -Encoding ascii

& (Join-Path $here 'op-test-steps.ps1') -Label $Label -Exe 'OpenPoseidon.exe' -NoXray -Mission $mission -Steps $stepFile `
    -Until ($Seconds + 1) 2>&1 | Select-Object -Last 2 | ForEach-Object { Write-Host $_ }

$out = Join-Path $GameDir "_mw\shots-$Label"
$resp = Join-Path $out 'responses.jsonl'
if (!(Test-Path $resp)) { Write-Host "[FAIL] no responses: $out"; exit 1 }
$samples = @()
foreach ($line in Get-Content $resp) {
    $r = $line | ConvertFrom-Json
    if ($r.cmd.cmd -ne 'diag_pathstats' -or !$r.resp.ok) { continue }
    $samples += [pscustomobject]@{ t = $r.t; s = $r.resp.result.stats }
}
if (!$samples.Count) { Write-Host "[FAIL] no diag_pathstats answers (Diag exe built?)"; exit 1 }
Write-Host ''
Write-Host ("Pathfinding: {0} groups of {1}{2}, {3:0} s, stuck = wanting to move, under 0.3 m in {4} s" -f $Groups, $PerGroup, $(if ($Mass) { ' (mass block)' } else { '' }), $Seconds, $StuckSec)
Write-Host '    t   units wanting moving stuckNow everStuck spun  toGo(m)  madeGood'
foreach ($x in $samples) {
    $s = $x.s
    Write-Host ('{0,5:0} {1,7} {2,7} {3,6} {4,8} {5,9} {6,4} {7,8:0} {8,8:P0}' -f $x.t, $s.units, $s.wanting, $s.moving, $s.stuckNow, $s.everStuck, $s.spun, $s.toGoNow, $s.madeGood)
}
$last = $samples[-1].s
Write-Host ''
Write-Host "Worst units at the end (still = seconds without moving now; stuckAll = seconds stuck over the run):"
foreach ($u in $last.worst) {
    Write-Host ('  {0,-14} at {1,7:0},{2,7:0} h{3,4:0.0}  still {4,4:0} s  stuckAll {5,4:0} s  spins {6}  to go {7,6:0} m  path {8,3}  {9}/{10}  leader {11}  {12}' -f `
        $u.unit, $u.pos[0], $u.pos[1], $u.pos[2], $u.still, $u.stuckAll, $u.spins, $u.toGo, $u.path, $u.state, $u.planning, $u.leader, $u.move)
}
$fail = 0
$share = if ($last.units -gt 0) { $last.stuckNow / $last.units } else { 1 }
if ($share -gt 0.05) { Write-Host ("[FAIL] {0:P0} of the units stuck at the end" -f $share); $fail = 1 } else { Write-Host ("[ok  ] {0:P1} stuck at the end" -f $share) }
if ($last.madeGood -lt 0.05) { Write-Host '[FAIL] they made no ground'; $fail = 1 } else { Write-Host ("[ok  ] made good {0:P0} of the way" -f $last.madeGood) }
Write-Host "pictures and logs: $out"
exit $fail
