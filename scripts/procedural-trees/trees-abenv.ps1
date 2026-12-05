param([string[]]$Arms, [int]$Rounds = 3, [string]$Pose = '5058.75 3902.55 75 151.2 0', [string]$Tag = 'abenv',
      [string]$Model = 'procedural\trees\oak_medium.p3d', [string]$Grid = '100,100,1,1,1,1')
# Arms: "name|ENV1=v1;ENV2=v2" -- interleaved, every arm sets every key it names.
$res = @()
foreach ($round in 1..$Rounds) {
    foreach ($a in $Arms) {
        $name, $envs = $a -split '\|', 2
        $saved = @{}
        foreach ($kv in ($envs -split ';' | Where-Object { $_ })) {
            $k, $v = $kv -split '=', 2
            $saved[$k] = [Environment]::GetEnvironmentVariable($k)
            [Environment]::SetEnvironmentVariable($k, $v)
        }
        $o = "D:\tmp\trees-shots\${Tag}_${name}_$round"
        & powershell -NoProfile -ExecutionPolicy Bypass -File D:\tmp\trees-smoke.ps1 -Model $Model -Out $o -Delay 900 -Grid $Grid -Pose $Pose | Out-Null
        foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) }
        if (-not (Test-Path "$o.json")) { Write-Host "missing $o.json"; continue }
        $j = Get-Content "$o.json" -Raw | ConvertFrom-Json
        $ms = { param($n) [math]::Round((($j.gpu_timings_ms | Where-Object name -eq $n).milliseconds), 2) }
        $res += [pscustomobject]@{ arm = $name; round = $round; total = (& $ms 'GPU frame total');
            colour = (& $ms '[container] 3D colour sub-pass'); colAlpha = (& $ms 'Objects: colour alpha-test');
            shadow1 = (& $ms 'Shadow cascade 1'); fps = [math]::Round($j.cpu_frame_phases_ms.avg_fps, 1) }
    }
}
$res | Format-Table -AutoSize
$res | Group-Object arm | ForEach-Object {
    $m = $_.Group
    [pscustomobject]@{ arm = $_.Name; total = [math]::Round(($m | Measure-Object total -Average).Average, 2);
        colour = [math]::Round(($m | Measure-Object colour -Average).Average, 2);
        colAlpha = [math]::Round(($m | Measure-Object colAlpha -Average).Average, 2);
        shadow1 = [math]::Round(($m | Measure-Object shadow1 -Average).Average, 2);
        fps = [math]::Round(($m | Measure-Object fps -Average).Average, 1) }
} | Format-Table -AutoSize
