param([string[]]$Arms = @('stock=data3d\str dub.p3d', 'gen=procedural\trees\oak_medium.p3d'), [int]$Rounds = 3,
      [string]$Grid = '5040,3850,10,10,12,-12', [string]$Pose = '5058.75 3902.55 75 151.2 0', [string]$Tag = 'ab')
$res = @()
foreach ($round in 1..$Rounds) {
    foreach ($a in $Arms) {
        $name, $model = $a -split '=', 2
        $o = "D:\tmp\trees-shots\${Tag}_${name}_$round"
        & powershell -NoProfile -ExecutionPolicy Bypass -File D:\tmp\trees-smoke.ps1 -Model $model -Out $o -Delay 900 -Grid $Grid -Pose $Pose | Out-Null
        if (-not (Test-Path "$o.json")) { Write-Host "missing $o.json"; continue }
        $j = Get-Content "$o.json" -Raw | ConvertFrom-Json
        $ms = { param($n) [math]::Round((($j.gpu_timings_ms | Where-Object name -eq $n).milliseconds), 2) }
        $res += [pscustomobject]@{ arm = $name; round = $round; total = (& $ms 'GPU frame total');
            preAlpha = (& $ms 'Objects: prepass alpha-test'); colAlpha = (& $ms 'Objects: colour alpha-test');
            shadow1 = (& $ms 'Shadow cascade 1'); colTris = $j.objects.color_tris; fps = [math]::Round($j.cpu_frame_phases_ms.avg_fps, 1) }
    }
}
$res | Format-Table -AutoSize
$res | Group-Object arm | ForEach-Object {
    $m = $_.Group
    [pscustomobject]@{ arm = $_.Name; total = [math]::Round(($m | Measure-Object total -Average).Average, 2);
        preAlpha = [math]::Round(($m | Measure-Object preAlpha -Average).Average, 2);
        colAlpha = [math]::Round(($m | Measure-Object colAlpha -Average).Average, 2);
        shadow1 = [math]::Round(($m | Measure-Object shadow1 -Average).Average, 2);
        fps = [math]::Round(($m | Measure-Object fps -Average).Average, 1) }
} | Format-Table -AutoSize
