param(
    [string]$Model = 'procedural\trees\oak_medium.p3d',
    [string]$Grid = '5070.8,3880.6,1,1,10,10',
    [string]$Pose = '5058.75 3902.55 72.5 151.2 12',
    [string]$Out = 'D:\tmp\trees-shots\shot',
    [int]$Delay = 1500,
    [string]$Extra = ''
)
$g = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault'
New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
$env:POSEIDON_TEST_MODEL_GRID = $Grid
$q = [char]34
$cmd = ".\OpenPoseidon.exe --check --render wgpu --window --width=1600 --height=900 --test-mission dev-missions\devtest.abel --test-type screenshot --test-model $q$Model$q --test-model-distance 100 --test-model-scale 0.05 --test-world-freefly $Pose --screenshot $Out.png --screenshot-delay $Delay --log-file $Out.log --capture-metrics $Out.json $Extra > $Out.stdout.txt 2>&1"
Push-Location $g
cmd /c $cmd
Write-Host "exit $LASTEXITCODE"
Pop-Location
