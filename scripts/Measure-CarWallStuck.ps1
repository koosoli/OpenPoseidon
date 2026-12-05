<#
.SYNOPSIS
    Counts stuck vehicles in a Test-CarWallStuck.ps1 -Conquest run's samples.txt: a vehicle is stuck when, over 30 s of
    game time, it moved under 1 m while its driver had an order (not unitReady) at every sample.
#>
param([Parameter(Mandatory)][string]$Samples, [double]$Window = 30, [double]$NearX = 5134, [double]$NearZ = 3955,
    [double]$NearRadius = 400)
$track = @{}
foreach ($line in Get-Content $Samples) {
    $parts = $line.Split('|', 2)
    if ($parts.Count -lt 2) { continue }
    $t = [double]$parts[0]
    foreach ($m in [regex]::Matches($parts[1], '\[(\d+),"([^"]+)",(-?[\d.eE+-]+),(-?[\d.eE+-]+),(\d),(\d)\]')) {
        $id = [int]$m.Groups[1].Value
        if (!$track.ContainsKey($id)) { $track[$id] = [Collections.Generic.List[object]]::new() }
        $track[$id].Add([pscustomobject]@{ t = $t; type = $m.Groups[2].Value; x = [double]$m.Groups[3].Value; z = [double]$m.Groups[4].Value
                ready = [int]$m.Groups[5].Value; tank = [int]$m.Groups[6].Value })
    }
}
$stuck = @()
foreach ($id in $track.Keys) {
    $s = $track[$id]
    $stuckTime = 0.0; $where = $null
    for ($i = 0; $i -lt $s.Count; $i++) {
        # the longest still span with an order from sample i
        $j = $i
        while ($j + 1 -lt $s.Count -and $s[$j + 1].ready -eq 0 -and $s[$i].ready -eq 0 -and
            [math]::Sqrt([math]::Pow($s[$j + 1].x - $s[$i].x, 2) + [math]::Pow($s[$j + 1].z - $s[$i].z, 2)) -lt 1.0) { $j++ }
        $span = $s[$j].t - $s[$i].t
        if ($span -ge $Window) {
            $stuckTime += $span; $where = $s[$i]; $i = $j
        }
    }
    if ($where) {
        $near = [math]::Sqrt([math]::Pow($where.x - $NearX, 2) + [math]::Pow($where.z - $NearZ, 2)) -lt $NearRadius
        $stuck += [pscustomobject]@{ id = $id; type = $where.type; x = [math]::Round($where.x); z = [math]::Round($where.z)
            stuckSeconds = [math]::Round($stuckTime); nearMorton = $near; tank = $where.tank }
    }
}
$total = $track.Count
"vehicles driven by the AI: $total; stuck (under 1 m in $Window s with an order): $($stuck.Count); near Morton: $(@($stuck | Where-Object nearMorton).Count); cars: $(@($stuck | Where-Object { $_.tank -eq 0 }).Count)"
$stuck | Sort-Object stuckSeconds -Descending | Format-Table -AutoSize | Out-String
