<#
.SYNOPSIS
    Copy the built game binaries into the retail Arma: Cold War Assault install.
.DESCRIPTION
    Deploys both binaries: OpenPoseidon.exe and wgpu_renderer.dll. Both, always
    - copying only one of them gives an instant "Entry Point Not Found" on launch,
    because the exe and the cdylib share a hand-written C ABI that changes between
    builds. That failure mode is why this is a script and not a Copy-Item you type.

    Staged default content packs and the available DLSS runtime are also copied.
    No original game archive or ColdWarAssault.exe is produced or touched:
    OpenPoseidon.exe is the only binary this project ships. There is deliberately ONE
    name. The folder is shared by several worktrees, and every mismatched-pair incident
    so far started with a second exe in it wearing a name someone recognised.

    Run Install.ps1 once per game install first (it copies BIN, fonts, dtaExt and the
    logo PBO out of the Demo); skipping it degrades silently into a dead Options menu.
.PARAMETER Preset
    CMake preset whose dist/ output to deploy (default win-x64-clang-rwdi).
.PARAMETER GameDir
    Target install. Defaults to the retail install found via the Steam registry.
.PARAMETER PruneStale
    Also delete the legacy PoseidonGame.exe and its PDB, left behind by the old name.
    Off by default - the retail ColdWarAssault.exe is never touched either way.
.PARAMETER SkipLoadCanary
    Do not run scripts/Check-LoadCanary.ps1 first (needs -LoadCanaryReason). The canary loads OFP
    Everon and native Reforger Everon with the pair being deployed, ~2 min, and refuses a deploy
    that hangs, loses objects or loads 50 % slower than tests/canary/load-baseline.json.
.EXAMPLE
    .\scripts\Deploy.ps1
.EXAMPLE
    .\scripts\Deploy.ps1 -Preset win-x64-clang-rel -PruneStale
#>
[CmdletBinding()]
param(
    [string]$Preset = 'win-x64-clang-rwdi',
    [string]$GameDir,
    [switch]$PruneStale,
    # Deploy even when this build is an ANCESTOR of what is already installed, i.e. a deliberate
    # roll-back. Without it that case throws; see the DEPLOYED-FROM check below for why.
    # Also deploys over a load-canary FAIL (the reasons are printed and stamped).
    [switch]$Force,
    # LOAD CANARY (2026-11-18): before anything is copied, scripts/Check-LoadCanary.ps1 loads OFP
    # Everon and native Reforger Everon with THIS dist pair and compares load time and object
    # counts with tests/canary/load-baseline.json. FAIL refuses the deploy (-Force overrides),
    # WARN deploys and says so. Skipping needs a reason, and "it takes two minutes" is not one:
    # three load regressions reached the owner in the week before this gate existed.
    [switch]$SkipLoadCanary,
    [string]$LoadCanaryReason = ''
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\CwaCommon.ps1"

if (-not $GameDir)
{
    $GameDir = Get-CwaRetailDir
    if (-not $GameDir) { throw "Retail install (Steam App $CwaRetailAppId) not found in registry. Pass -GameDir." }
}
if (-not (Test-Path -LiteralPath $GameDir)) { throw "Game directory does not exist: $GameDir" }

$repoRoot = Split-Path $PSScriptRoot -Parent
$suffix   = ($Preset -split '-')[-1]
$distDir  = Join-Path $repoRoot "dist\x64-win-$suffix"

# A direct CMake engine build does not regenerate the managed visual PBO.
# Reject stale staged content before any game-folder mutation or new source stamp.
$visualStage = Join-Path $distDir 'assets/Mods/@OP_VisualUpgrade'
if (Test-Path -LiteralPath $visualStage) {
    & "$PSScriptRoot/Assert-DefaultMaterialPackage.ps1" `
        -Archive (Join-Path $visualStage 'AddOns/op_ground_materials.pbo') `
        -ExpectedManifest (Join-Path $repoRoot 'content/default-packs/visual/material-overrides.json') `
        -ToolsExe (Join-Path $distDir 'PoseidonTools.exe') `
        -EvidenceDirectory (Join-Path $repoRoot 'build/deploy-material-preflight') | Out-Null
}

# The two files that must move together. Order is deliberate: the DLL lands first, so
# a half-finished deploy leaves the OLD exe against the NEW dll (which fails loudly at
# startup) rather than a new exe against an old dll (which can fail much later).
$payload = @('wgpu_renderer.dll', 'OpenPoseidon.exe')

# NTFS is case-INSENSITIVE but case-PRESERVING: copying `OpenPoseidon.exe` over a file already
# called `openposeidon.exe` overwrites the bytes and keeps the OLD name on disk. The rename to
# capitals would then be invisible in the game folder forever, and the only symptom is a
# lower-case name nobody can explain. Delete a differently-cased match first so the new casing
# actually lands.
foreach ($name in $payload)
{
    $existing = Get-ChildItem -LiteralPath $GameDir -Filter $name -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -cne $name }
    foreach ($stale in $existing)
    {
        Remove-Item -LiteralPath $stale.FullName -Force
        Write-Host ("  ~ {0} -> {1} (case corrected)" -f $stale.Name, $name)
    }
}

foreach ($name in $payload)
{
    $src = Join-Path $distDir $name
    if (-not (Test-Path -LiteralPath $src))
    {
        throw "Not built: $src`n  Build first: .\scripts\Build.ps1 -Preset $Preset"
    }
}

# WHICH BRANCH IS ALREADY INSTALLED, and is this build actually newer than it?
#
# This check exists because its absence cost a whole session. Several worktrees deploy into this
# one game folder, and `wgpu_renderer.dll` is shared by every exe in it. On 2026-08-22 this script
# copied a dll built from a branch 152 commits BEHIND the one already installed, over the top of a
# matched pair. Nothing failed: the exe still launched, the ABI still matched by luck, and the
# renderer silently lost the road-lighting, texture-streaming and vegetation fixes that lived in
# those 152 commits. The symptoms read as fresh rendering regressions, which is how they were
# reported, and three of them were chased as new bugs before anyone looked at the file dates.
#
# DEPLOYED-FROM.txt is the existing convention for recording this; it was being read by nobody and
# written by nobody but the session that created it. Now it is both.
$stampPath = Join-Path $GameDir 'DEPLOYED-FROM.txt'
$branch = (& git -C $repoRoot rev-parse --abbrev-ref HEAD 2>$null)
$commit = (& git -C $repoRoot rev-parse --short HEAD 2>$null)

# The other half of the staleness problem, and the one the DEPLOYED-FROM check cannot
# see: this build may be current against the GAME FOLDER and still be behind what
# another agent has already published. Deploying it does not lose their commits, but it
# does mean the binary in the folder is not the branch anyone is working from -- and the
# next capture gets attributed to the wrong commit.
#
# A warning, not a refusal: deploying a local build to test it is legitimate and common.
# What is not legitimate is doing it WITHOUT KNOWING, which is the same principle as the
# provenance line further down.
# Windows PowerShell 5.1 turns ANY native stderr line into a terminating error under 'Stop', even
# with 2>$null -- so a local branch with no upstream, or an upstream of another name, aborted the
# whole deploy here instead of reaching the warning below. These probes are advisory: let git
# complain and read its exit code.
$savedPreference = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
$upstream = (& git -C $repoRoot rev-parse --abbrev-ref --symbolic-full-name '@{u}' 2>$null)
$upstreamFound = $LASTEXITCODE -eq 0 -and -not [string]::IsNullOrWhiteSpace($upstream)
if ($upstreamFound)
{
    & git -C $repoRoot fetch --quiet ($upstream -split '/')[0] 2>$null
}
$ErrorActionPreference = $savedPreference
if ($upstreamFound)
{
    $behind = (& git -C $repoRoot rev-list --count "HEAD..$upstream" 2>$null)
    if ($LASTEXITCODE -eq 0 -and [int]$behind -gt 0)
    {
        Write-Warning "This build is $behind commit(s) behind $upstream. Deploying it installs a binary that is NOT the published branch. Rebase first unless you are deliberately testing a local change: git pull --rebase $(($upstream -split '/')[0]) $branch"
    }
}
else
{
    Write-Warning "'$branch' tracks no remote, so nothing can tell you whether it is behind. Run scripts\Use-RepoHooks.ps1."
}
# THE STAMP MUST NOT LIE. It records HEAD, but nothing above checks that dist/ was BUILT from
# HEAD. Two ways it was not, both seen on 2026-09-01:
#  1. dist staging failed silently. CMake copies wgpu_renderer.dll into dist/ after every link;
#     a running game instance holds that DLL, the copy fails, the exe in dist/ keeps its old
#     timestamp -- and the build reports success. Three consecutive "successful" builds left
#     dist/ on a binary two rounds old, and every measurement of them was of code that was
#     not in the binary. The build-tree exe is the ground truth: if it is NEWER than the dist
#     copy, staging did not happen.
#  2. the tree is dirty. HEAD names a commit; the binary may contain uncommitted edits from
#     this or another agent. That is legitimate for a local test but the stamp must say so,
#     or the next capture is attributed to a commit that does not contain what ran.
$buildDir = Join-Path $repoRoot "build\$Preset"
$buildPairs = @{
    'OpenPoseidon.exe'  = Join-Path $buildDir 'apps\cwr\Game\OpenPoseidon.exe'
    'wgpu_renderer.dll' = Join-Path $buildDir 'engine\WgpuRenderer\wgpu_renderer.dll'
}
foreach ($name in $payload)
{
    $built = $buildPairs[$name]
    $staged = Join-Path $distDir $name
    if ((Test-Path -LiteralPath $built) -and (Test-Path -LiteralPath $staged))
    {
        $builtTime  = (Get-Item -LiteralPath $built).LastWriteTime
        $stagedTime = (Get-Item -LiteralPath $staged).LastWriteTime
        if ($builtTime -gt $stagedTime.AddSeconds(2))
        {
            $msg = "$name in dist/ ($stagedTime) is OLDER than the one the build produced ($builtTime): " +
                   "dist staging failed silently -- almost always because a game instance held the DLL. " +
                   "Close the game, rebuild, and deploy the binary you actually built. -Force overrides."
            if (-not $Force) { throw $msg }
            Write-Warning $msg
        }
    }
}
$dirty = (& git -C $repoRoot status --porcelain --untracked-files=no 2>$null | Where-Object { $_ -notmatch 'Cargo\.lock$' })
$dirtyTag = ''
if ($dirty)
{
    $dirtyTag = '+dirty'
    Write-Warning ("Working tree has {0} uncommitted change(s); the binary may contain edits HEAD does not. " +
                   "Stamping as '{1}{2}' so a capture cannot be attributed to a clean commit." -f @($dirty).Count, $commit, $dirtyTag)
}

if (Test-Path -LiteralPath $stampPath)
{
    $prev = (Get-Content -LiteralPath $stampPath -TotalCount 1)
    Write-Host "Installed now: $prev"
    # If the previous stamp names a commit we can resolve, refuse to go backwards without -Force.
    # The stamp is "<branch> <commit> <time> <tool>". Take the commit FIELD: a regex over the whole
    # line matched the date inside branch names like codex/whole-world-horizon-20261008 (digits are hex).
    $prevFields = @($prev -split '\s+')
    if ($commit -and $prevFields.Count -ge 2 -and $prevFields[1] -match '^([0-9a-f]{7,40})(\+dirty)?$')
    {
        $prevCommit = $matches[1]
        & git -C $repoRoot merge-base --is-ancestor $commit $prevCommit 2>$null
        $isAncestor = ($LASTEXITCODE -eq 0)
        $behind = [int](& git -C $repoRoot rev-list --count "$commit..$prevCommit" 2>$null)
        # STRICT ancestor only. `merge-base --is-ancestor X X` is true for a commit and itself,
        # so redeploying the SAME build -- which is what happens every time you rebuild and push
        # the same commit again, or pass -PruneStale -- would otherwise be refused as a rollback.
        # 0 commits behind is not a rollback; it is the normal case.
        if ($isAncestor -and $behind -gt 0)
        {
            $msg = "This build ($branch $commit) is an ANCESTOR of what is already installed " +
                   "($prevCommit), $behind commits behind. Deploying it would silently REMOVE " +
                   "everything in those commits. Rebase onto the installed branch first, or pass " +
                   "-Force if you genuinely mean to roll back."
            if (-not $Force) { throw $msg }
            Write-Warning $msg
        }
    }
}

$contentPayload = @()
foreach ($name in @('mission.sqm','init.sqs')) {
    $relative = "assets/menu/RoughSea.Intro/$name"
    $source = Join-Path $distDir $relative
    if (!(Test-Path -LiteralPath $source)) { throw "Missing authored menu scene: $source. Run Build.ps1." }
    $contentPayload += @{Source=$source; Relative=$relative}
}
$menuLogo = Join-Path $distDir 'assets/ui/openposeidon_logo.paa'
if (Test-Path -LiteralPath $menuLogo) {
    $contentPayload += @{Source=$menuLogo; Relative='assets/ui/openposeidon_logo.paa'}
}
foreach ($name in @('m16','rifle','ak_rifle','scoped_rifle','smg','machinegun','launcher','pistol','binoculars','nvg','magazine','curved_magazine','grenade','smoke','satchel','mine','rocket')) {
    $relative = 'assets/inventory/' + $name + '.paa'
    $source = Join-Path $distDir $relative
    if (!(Test-Path -LiteralPath $source) -or (Get-Item -LiteralPath $source).Length -eq 0) {
        throw "Missing own inventory icon: $source. Run Build.ps1."
    }
    $contentPayload += @{Source=$source; Relative=$relative}
}
# The arsenal's own scenes (UI/OPArsenal: the main menu's ARSENAL entry), staged from the repo's assets\arsenal.
$arsenalDir = Join-Path $distDir 'assets/arsenal'
foreach ($file in Get-ChildItem -LiteralPath $arsenalDir -Recurse -File -ErrorAction SilentlyContinue) {
    $contentPayload += @{Source=$file.FullName; Relative=('assets/arsenal/' + $file.FullName.Substring($arsenalDir.Length + 1).Replace([IO.Path]::DirectorySeparatorChar, '/'))}
}
# The near grass blade layers (CC0, docs/assets/source-registry.yaml) -- staged from the repo's
# assets\grass by the build; the renderer falls back to procedural blades without them.
# The local Paradee voice (Conquest's radio, NPC chat): model, dictionary and ONNX Runtime, staged by Build-Voice.ps1.
if (!(Test-Path -LiteralPath (Join-Path $distDir 'assets/voice/paradee/paradee_int8.onnx'))) {
    & (Join-Path $PSScriptRoot 'Build-Voice.ps1') -Preset $Preset
}
$voiceDir = Join-Path $distDir 'assets/voice'
foreach ($file in Get-ChildItem -LiteralPath $voiceDir -Recurse -File -ErrorAction SilentlyContinue) {
    $contentPayload += @{Source=$file.FullName; Relative=('assets/voice/' + $file.FullName.Substring($voiceDir.Length + 1).Replace([IO.Path]::DirectorySeparatorChar, '/'))}
}
foreach ($file in Get-ChildItem -LiteralPath (Join-Path $distDir 'assets/grass') -File -Filter 'meadow-grass-blade-*.png' -ErrorAction SilentlyContinue) {
    $contentPayload += @{Source=$file.FullName; Relative=('assets/grass/' + $file.Name)}
}
# GRASS-LOOK2 blade layers (CC0 Poly Haven, scripts/build_grass_blade_atlas_look2.py), read only under WGR_GRASS_LOOK2=1.
foreach ($file in Get-ChildItem -LiteralPath (Join-Path $distDir 'assets/grass/look2') -File -Filter 'meadow-grass-blade-*.png' -ErrorAction SilentlyContinue) {
    $contentPayload += @{Source=$file.FullName; Relative=('assets/grass/look2/' + $file.Name)}
}
# ROOF-RELIEF: @OP_RetailHD (the retail roofs with relief derived from their own tile outlines, APL-SA) is built from
# THIS retail install and installed beside the feature packs; ModCollection mounts it when present. It stays out of
# dist/assets, so Package-Share.ps1 never ships it. No retail Data.pbo here = nothing built, nothing installed.
if (Test-Path -LiteralPath (Join-Path $GameDir 'Dta/Data.pbo')) {
    & (Join-Path $PSScriptRoot 'Build-RetailHDPack.ps1') -Preset $Preset -RetailDir $GameDir | Out-Null
    $retailHd = Join-Path $distDir 'retail-hd/@OP_RetailHD'
    foreach ($file in Get-ChildItem -LiteralPath $retailHd -Recurse -File -ErrorAction SilentlyContinue) {
        $contentPayload += @{Source=$file.FullName; Relative=('assets/Mods/@OP_RetailHD/' + $file.FullName.Substring($retailHd.Length + 1).Replace([IO.Path]::DirectorySeparatorChar, '/'))}
    }
}
# The Desert Island ICBM scripts (whole world; WholeWorldDisplay copies them into the Earth mission).
foreach ($file in Get-ChildItem -LiteralPath (Join-Path $distDir 'assets/earth/icbm') -File -Filter '*.sqs' -ErrorAction SilentlyContinue) {
    $contentPayload += @{Source=$file.FullName; Relative=('assets/earth/icbm/' + $file.Name)}
}
# The whole world's moon surface map (NASA LRO WAC mosaic, tools/sky/make_moon_albedo.py) and topography
# (LRO LOLA, tools/sky/make_moon_relief.py); without them the renderer draws procedural maria on a sphere.
foreach ($file in Get-ChildItem -LiteralPath (Join-Path $distDir 'assets/earth/moon') -File -ErrorAction SilentlyContinue | Where-Object { $_.Extension -in '.pmoon', '.pmoh' }) {
    $contentPayload += @{Source=$file.FullName; Relative=('assets/earth/moon/' + $file.Name)}
}
# The whole world's ground-material atlas (FABLEFLIGHT WP2, EARTH-GROUND2; scripts/Prepare-EarthGroundMaterials.py,
# Poly Haven CC0). Not deployed before 2026-11-29: the game folder had no atlas, so the ground materials never ran there.
foreach ($file in Get-ChildItem -LiteralPath (Join-Path $distDir 'assets/earth/ground') -File -ErrorAction SilentlyContinue) {
    $contentPayload += @{Source=$file.FullName; Relative=('assets/earth/ground/' + $file.Name)}
}
# GROVE-INGAME-GEN: the Grove tree generator and what it grows from (grove-gen, recipes, species, photo barks), staged
# by Build-GrovePacks.ps1. The game grows the Grove packs from them on its first start (GroveCache) instead of shipping
# them; without them it keeps a staged @OP_Grove* pack or the stock trees.
$groveDir = Join-Path $distDir 'assets/grove'
foreach ($file in Get-ChildItem -LiteralPath $groveDir -Recurse -File -ErrorAction SilentlyContinue) {
    $contentPayload += @{Source=$file.FullName; Relative=('assets/grove/' + $file.FullName.Substring($groveDir.Length + 1).Replace([IO.Path]::DirectorySeparatorChar, '/'))}
}
# Engine feature packs live in assets\Mods (owner 2026-10-20: the game is exe + dll + assets\);
# maps stay in Mods. A pack still installed at its old Mods\ location is removed after the copy.
$relocatedPacks = @()
foreach ($pack in @(
    # (op_swv.pbo: SW Vegetation's trees and forest blocks, on by default since c7ed534f9, OP_HEDGES=0 turns the pack's
    #  redirects off; staged only where its source mod is on disk)
    @{Folder='assets/Mods/@OP_VisualUpgrade'; Archive='op_ground_materials.pbo'; Source='visual'; Builder='Build-DefaultContent.ps1'; ExtraArchives=@('op_swv.pbo')},
    @{Folder='assets/Mods/@OP_VehicleActions'; Archive='op_jeep_actions.pbo'; Source='vehicle-actions'; Builder='Build-VehicleActions.ps1'},
    @{Folder='assets/Mods/@OP_Swim'; Archive='swim.pbo'; Source='swim'; Builder='Build-Swim.ps1'},
    @{Folder='assets/Mods/@OP_VFXWeapons'; Archive='op_vfx_weapons.pbo'; Source='vfx-weapons'; Builder='Build-VFXWeapons.ps1'; Extra=@('scripts/default-content/generate_vfx_launcher.py', 'scripts/default-content/generate_rifle.py')},
    @{Folder='assets/Mods/@OP_Conquest'; Archive='op_conquest.pbo'; Source='conquest'; Builder='Build-Conquest.ps1'},
    @{Folder='assets/Mods/@OP_TidewaterBoat'; Archive='op_tidewater_boat.pbo'; Source='tidewater-boat'; Builder='Build-TidewaterBoat.ps1'},
    @{Folder='assets/Mods/@OP_TidewaterWildlife'; Archive='op_tidewater_wildlife.pbo'; Source='tidewater-wildlife'; Builder='Build-TidewaterWildlife.ps1'},
    @{Folder='assets/Mods/@OP_ForestSound'; Archive='op_forest_sound.pbo'; Source='forest-sound'; Builder='Build-ForestSound.ps1'},
    @{Folder='assets/Mods/@OP_Thunder'; Archive='op_thunder.pbo'; Source='thunder'; Builder='Build-Thunder.ps1'; Extra=@('scripts/default-content/make_thunder_bank.py')},
    # (the battleship is all generator: a change to it alone must restage the pack too)
    @{Folder='assets/Mods/@OP_Battleship'; Archive='op_battleship.pbo'; Source='battleship'; Builder='Build-Battleship.ps1'; Extra=@('scripts/default-content/generate_battleship.py', 'scripts/default-content/generate_sketchfab_ship.py')},
    @{Folder='assets/Mods/@OP_Rifles'; Archive='op_rifles.pbo'; Source='rifles'; Builder='Build-Rifles.ps1'; Extra=@('scripts/default-content/generate_rifle.py')},
    # (the tanks are the retail models' levels and the new visual ones: Build-Tanks.ps1 reads the retail data and needs
    # the PoseidonFormatsDLL target built)
    @{Folder='assets/Mods/@OP_Tanks'; Archive='op_tanks.pbo'; Source='tanks'; Builder='Build-Tanks.ps1'; Extra=@('scripts/default-content/generate_tank.py')},
    @{Folder='assets/Mods/@OP_Planes'; Archive='op_planes.pbo'; Source='planes'; Builder='Build-Planes.ps1'; Extra=@('scripts/default-content/generate_plane.py', 'scripts/default-content/generate_tank.py')},
    @{Folder='assets/Mods/@OP_Jet'; Archive='op_jet.pbo'; Source='jet'; Builder='Build-Jet.ps1'; Extra=@('scripts/default-content/f16/generate_jet.py', 'scripts/default-content/generate_plane.py', 'scripts/default-content/generate_tank.py')},
    # (W6 forest upgrade: all generator, its entries opt-in with OP_TREES=1)
    @{Folder='assets/Mods/@OP_ForestUpgrade'; Archive='op_forest_upgrade.pbo'; Source='forest-upgrade'; Builder='Build-ForestUpgrade.ps1'; Extra=@('scripts/default-content/generate_trees.py', 'scripts/default-content/build_forest_upgrade.py', 'scripts/default-content/paa_dxt5.py')},
    # (Poly Haven's CC0 forest-floor pieces, from the committed converted source; entries on by default, OP_FOREST_GROUND=0 off)
    @{Folder='assets/Mods/@OP_ForestGround'; Archive='op_forest_ground.pbo'; Source='forest-ground'; Builder='Build-ForestGround.ps1'; Extra=@('scripts/default-content/build_forest_ground.py', 'scripts/default-content/generate_tank.py')},
    @{Folder='assets/Mods/@OP_CoastRocks'; Archive='op_coast_rocks.pbo'; Source='coast-rocks'; Builder='Build-CoastRocks.ps1'; Extra=@('scripts/default-content/build_coast_rocks.py', 'scripts/default-content/build_forest_ground.py', 'scripts/default-content/generate_tank.py')},
    # (Quixel Megascans forest-ground pieces, Fab Standard License: the repository holds only the compiled archive and
    #  LICENSE-FAB.md in content/fab-packs/fab-forest; entries on by default, OP_FAB_FOREST=0 off)
    @{Folder='assets/Mods/@OP_FabForest'; Archive='op_fab_forest.pbo'; Source='../fab-packs/fab-forest'; Builder='Build-FabForest.ps1'},
    # (FOREST-TREES: the forest blocks rebuilt from generated trees on Poly Haven's CC0 bark; the stock blocks come from
    #  the retail Data3D.pbo at build time; entries opt-in, OP_FOREST_TREES=1 on)
    @{Folder='assets/Mods/@OP_ForestTrees'; Archive='op_forest_trees.pbo'; Source='forest-trees'; Builder='Build-ForestTrees.ps1'; Extra=@('scripts/default-content/build_forest_trees.py')},
    # (GROVE-TREES / GROVE-SINGLES are not shipped any more: the game grows them from assets\grove on its first start,
    #  GROVE-INGAME-GEN; an @OP_Grove* already in the game folder stays as the fallback, and Build-GrovePacks.ps1
    #  -Packs / -Download can still stage one into dist by hand -- it is then not deployed.)
    # (Quixel Megascans snow, Fab Standard License: compiled archive + LICENSE-FAB.md in content/fab-packs/fab-snow)
    @{Folder='assets/Mods/@OP_FabSnow'; Archive='op_fab_snow.pbo'; Source='../fab-packs/fab-snow'; Builder='Build-FabSnow.ps1'},
    # (Quixel Megascans cliff, moor, peat and road surfaces, Fab Standard License: compiled archive + LICENSE-FAB.md in
    #  content/fab-packs/fab-ground; opt-in at run time, WGR_FAB_GROUND=1 / WGR_ROAD_PBR=2)
    @{Folder='assets/Mods/@OP_FabGround'; Archive='op_fab_ground.pbo'; Source='../fab-packs/fab-ground'; Builder='Build-FabGround.ps1'},
    # (OFP-BUILDINGS-V2 variant A: Megascans roof tiles / painted brick on two retail building textures, Fab Standard
    #  License, compiled archive + LICENSE-FAB.md in content/fab-packs/fab-buildings; a DEFAULT pack since 2026-11-24 (owner);
    #  WGR_TEX_UPGRADE_BUILDINGS_FAB=0 keeps the retail textures)
    @{Folder='assets/Mods/@OP_FabBuildings'; Archive='op_fab_buildings.pbo'; Source='../fab-packs/fab-buildings'; Builder='Build-FabBuildings.ps1'})) {
    $relocatedPacks += ($pack.Folder -replace '^assets/', '')
    $sourcePack = Join-Path $distDir $pack.Folder
    # A pack staged before its source last changed is rebuilt, not shipped. A cmake build does not restage the packs
    # (Build.ps1 does), so dist\ can hold an archive older than the code it ships with: on 2026-10-22 a deploy put
    # a swim.pbo from before the jump moves next to an exe that plays them, and the owner jumped with no animation.
    $packSource = Join-Path $repoRoot ('content/default-packs/' + $pack.Source)
    $staged = Join-Path $sourcePack ('AddOns/' + $pack.Archive)
    if (Test-Path -LiteralPath $packSource) {
        $sources = @(Get-ChildItem -LiteralPath $packSource -Recurse -File)
        foreach ($extra in @($pack.Extra)) { if ($extra) { $sources += @(Get-Item -LiteralPath (Join-Path $repoRoot $extra)) } }
        $newest = $sources | Sort-Object LastWriteTimeUtc -Descending | Select-Object -First 1
        if (!(Test-Path -LiteralPath $staged) -or ($newest -and $newest.LastWriteTimeUtc -gt (Get-Item -LiteralPath $staged).LastWriteTimeUtc)) {
            Write-Host ("Restaging {0}: {1} is newer than the staged {2}" -f $pack.Folder, $newest.Name, $pack.Archive)
            & (Join-Path $PSScriptRoot $pack.Builder) -Preset $Preset
            if (!(Test-Path -LiteralPath $staged) -or (Get-Item -LiteralPath $staged).LastWriteTimeUtc -lt $newest.LastWriteTimeUtc) {
                throw "Could not restage $($pack.Folder) from $packSource ($($pack.Builder))"
            }
        }
    }
    if (!(Test-Path -LiteralPath $sourcePack)) { continue }
    $metadata = Join-Path $sourcePack 'mod.json'
    $archive = Join-Path $sourcePack ('AddOns/' + $pack.Archive)
    if (!(Test-Path -LiteralPath $metadata) -or !(Test-Path -LiteralPath $archive)) {
        throw "Incomplete default content staging: $sourcePack"
    }
    $manifest = Get-Content -LiteralPath $metadata -Raw | ConvertFrom-Json
    if ($manifest.defaultContentApi -cne '1' -or !$manifest.version -or (Get-Item -LiteralPath $archive).Length -eq 0) {
        throw "Invalid default content staging: $sourcePack"
    }
    $existingManifest = Join-Path $GameDir ($pack.Folder + '/mod.json')
    $existingFolder = Join-Path $GameDir $pack.Folder
    if (Test-Path -LiteralPath $existingFolder) {
        if (!(Test-Path -LiteralPath $existingManifest)) { throw "Refusing to overwrite unmanaged folder: $existingFolder" }
        $existing = Get-Content -LiteralPath $existingManifest -Raw | ConvertFrom-Json
        if ($existing.defaultContentApi -cne '1') { throw "Refusing to overwrite unmanaged pack: $existingFolder" }
    }
    $contentPayload += @{Source=$metadata; Relative=($pack.Folder + '/mod.json')}
    $contentPayload += @{Source=$archive; Relative=($pack.Folder + '/AddOns/' + $pack.Archive)}
    # A pack's further archives ship when they were staged; the pack's models.json can point into them.
    foreach ($extraArchive in @($pack.ExtraArchives)) {
        if (!$extraArchive) { continue }
        $extraPath = Join-Path $sourcePack ('AddOns/' + $extraArchive)
        if (Test-Path -LiteralPath $extraPath) {
            $contentPayload += @{Source=$extraPath; Relative=($pack.Folder + '/AddOns/' + $extraArchive)}
        }
    }
    # Single-player missions and, for packs that ship them (Conquest), multiplayer missions.
    foreach ($missionFolder in @('Missions', 'MPMissions')) {
        $missions = Join-Path $sourcePack $missionFolder
        if (Test-Path -LiteralPath $missions) {
            foreach ($file in Get-ChildItem -LiteralPath $missions -Recurse -File) {
                $contentPayload += @{Source=$file.FullName; Relative=($pack.Folder + '/' + $missionFolder + '/' + $file.FullName.Substring($missions.Length+1))}
            }
        }
    }
}

# LOAD CANARY: the pair about to be copied loads both Everons within the baseline, before the game
# folder is touched. It runs the dist pair from a private copy with the INSTALLED data, so a content
# pack change is not what it measures -- the exe and the DLL are. Deploy already holds the exclusive
# game lock (with-game-lock.sh), so the canary runs inside that hold rather than queueing again.
$canaryTag = 'load-canary=SKIPPED'
$canaryHashes = $null
if ($SkipLoadCanary)
{
    if ([string]::IsNullOrWhiteSpace($LoadCanaryReason)) { throw "-SkipLoadCanary needs -LoadCanaryReason '<why>'. The canary is the only check that loads a world before the owner does." }
    Write-Host ("!" * 78) -ForegroundColor Yellow
    Write-Host "LOAD CANARY SKIPPED: $LoadCanaryReason" -ForegroundColor Yellow
    Write-Host ("!" * 78) -ForegroundColor Yellow
}
else
{
    $canaryOut = Join-Path $repoRoot ('build\load-canary\deploy-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
    $savedPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    & "$PSScriptRoot\Check-LoadCanary.ps1" -Exe (Join-Path $distDir 'OpenPoseidon.exe') -GameDir $GameDir -Out $canaryOut
    $canaryRc = $LASTEXITCODE
    $ErrorActionPreference = $savedPreference
    $canaryReasons = @()
    $canaryResult = Join-Path $canaryOut 'result.json'
    if (Test-Path -LiteralPath $canaryResult)
    {
        $parsed = Get-Content -LiteralPath $canaryResult -Raw | ConvertFrom-Json
        $canaryReasons = @($parsed.reasons)
        $canaryHashes = $parsed.sha256
    }
    if ($canaryRc -ge 2 -or $null -eq $canaryRc)
    {
        $msg = "LOAD CANARY FAILED -- not deploying. " + ($canaryReasons -join ' | ') + " (logs: $canaryOut)"
        if (-not $Force) { throw ($msg + " -- fix it, or -Force to deploy anyway and own the reason.") }
        Write-Host ("!" * 78) -ForegroundColor Red
        Write-Host "DEPLOYING DESPITE A LOAD CANARY FAIL (-Force): $($canaryReasons -join ' | ')" -ForegroundColor Red
        Write-Host ("!" * 78) -ForegroundColor Red
        $canaryTag = 'load-canary=FAIL-forced'
    }
    elseif ($canaryRc -eq 1)
    {
        Write-Host ("!" * 78) -ForegroundColor Yellow
        Write-Host "LOAD CANARY WARN -- deploying, but tell the owner: $($canaryReasons -join ' | ')" -ForegroundColor Yellow
        Write-Host ("!" * 78) -ForegroundColor Yellow
        $canaryTag = 'load-canary=WARN'
    }
    else { $canaryTag = 'load-canary=PASS' }
}

Write-Host "From: $distDir"
Write-Host "To:   $GameDir`n"

if (Test-Path -LiteralPath (Join-Path $GameDir 'OpenPoseidon.exe')) {
    & "$PSScriptRoot/Move-DefaultContentToMods.ps1" -GameDir $GameDir
}

# The canary must have tested exactly these bytes: a build that restaged dist\ in the meantime
# (another agent, a background cmake) would otherwise be deployed untested.
if ($canaryHashes)
{
    foreach ($check in @(@('OpenPoseidon.exe', $canaryHashes.exe), @('wgpu_renderer.dll', $canaryHashes.dll)))
    {
        $now = (Get-FileHash -LiteralPath (Join-Path $distDir $check[0]) -Algorithm SHA256).Hash
        if ($now -ne $check[1]) { throw "$($check[0]) in dist\ changed after the load canary tested it ($($check[1].Substring(0,12)) -> $($now.Substring(0,12))). Deploy again." }
    }
}

foreach ($name in $payload)
{
    $src = Join-Path $distDir $name
    $dst = Join-Path $GameDir $name
    Copy-Item -LiteralPath $src -Destination $dst -Force
    $stamp = (Get-Item -LiteralPath $src).LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss')
    Write-Host ("  + {0,-22} {1,10:N0} bytes  built {2}" -f $name, (Get-Item -LiteralPath $dst).Length, $stamp)
}

# The Island Editor (main menu "ISLAND EDITOR") is a standalone exe with no renderer DLL of its own,
# so it is not part of the matched pair above; it is installed beside the game when it was built.
$islandEditor = Join-Path $distDir 'PoseidonIslandEditor.exe'
if (Test-Path -LiteralPath $islandEditor) {
    Copy-Item -LiteralPath $islandEditor -Destination (Join-Path $GameDir 'PoseidonIslandEditor.exe') -Force
    Write-Host "  + PoseidonIslandEditor.exe"
}

function Get-ContentPayloadHash([string]$Path) {
    $stream = [IO.File]::OpenRead($Path)
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($sha.ComputeHash($stream)) }
    finally { $sha.Dispose(); $stream.Dispose() }
}
foreach ($item in $contentPayload) {
    $destination = Join-Path $GameDir $item.Relative
    New-Item -ItemType Directory -Force (Split-Path $destination -Parent) | Out-Null
    # An identical installed file is left alone: re-copying it fails while another program
    # holds it open (Blender's PBO add-on had op_ground_materials.pbo open on 2026-10-17 and
    # stopped the deploy after the binaries were already copied, so the stamp below was never
    # written and named an older commit than the one installed).
    if ((Test-Path -LiteralPath $destination) -and
        (Get-ContentPayloadHash $item.Source) -eq (Get-ContentPayloadHash $destination)) {
        Write-Host "  = $($item.Relative)"
        continue
    }
    Copy-Item -LiteralPath $item.Source -Destination $destination -Force
    if ((Get-ContentPayloadHash $item.Source) -ne (Get-ContentPayloadHash $destination)) {
        throw "Default content verification failed: $destination"
    }
    Write-Host "  + $($item.Relative)"
}

# Feature packs moved to assets\Mods: retire their old Mods\ copies, but only the files a deploy
# put there (mod.json, the pack archive, and missions the new pack ships too). Anything else -- a
# mission someone added -- is kept and reported, never deleted.
foreach ($old in $relocatedPacks) {
    $oldDir = Join-Path $GameDir $old
    $newDir = Join-Path $GameDir ('assets/' + $old)
    if (!(Test-Path -LiteralPath $oldDir) -or !(Test-Path -LiteralPath (Join-Path $newDir 'mod.json'))) { continue }
    $oldManifest = Join-Path $oldDir 'mod.json'
    if (!(Test-Path -LiteralPath $oldManifest)) { Write-Warning "Not removing unmanaged $oldDir"; continue }
    if ((Get-Content -LiteralPath $oldManifest -Raw | ConvertFrom-Json).defaultContentApi -cne '1') { Write-Warning "Not removing unmanaged $oldDir"; continue }
    foreach ($file in Get-ChildItem -LiteralPath $oldDir -Recurse -File) {
        $rel = $file.FullName.Substring($oldDir.Length + 1)
        $managed = ($rel -eq 'mod.json') -or ($rel -like 'AddOns\*.pbo') -or
                   ((($rel -like 'Missions\*') -or ($rel -like 'MPMissions\*')) -and (Test-Path -LiteralPath (Join-Path $newDir $rel)))
        if ($managed) { Remove-Item -LiteralPath $file.FullName -Force }
    }
    Get-ChildItem -LiteralPath $oldDir -Recurse -Directory | Sort-Object { $_.FullName.Length } -Descending |
        Where-Object { @(Get-ChildItem -LiteralPath $_.FullName -Force).Count -eq 0 } | Remove-Item -Force
    if (@(Get-ChildItem -LiteralPath $oldDir -Recurse -File).Count -eq 0) {
        Remove-Item -LiteralPath $oldDir -Recurse -Force
        Write-Host "  - $old (moved to assets\$old)"
    } else {
        Write-Warning "$old kept files a deploy did not put there; the engine now loads assets\$old instead."
    }
}

if ($PruneStale)
{
    foreach ($name in @('PoseidonGame.exe', 'PoseidonGame.pdb'))
    {
        $stale = Join-Path $GameDir $name
        if (Test-Path -LiteralPath $stale)
        {
            Remove-Item -LiteralPath $stale -Force
            Write-Host "  - $name (legacy name, superseded by OpenPoseidon.exe)"
        }
    }
}
else
{
    # Warn rather than delete: an old PoseidonGame.exe next to a new wgpu_renderer.dll
    # is exactly the ABI mismatch above, and someone's desktop shortcut may point at it.
    $stale = Join-Path $GameDir 'PoseidonGame.exe'
    if (Test-Path -LiteralPath $stale)
    {
        Write-Warning "PoseidonGame.exe is still in the game folder. That is the OLD name for this client, it is NOT matched to the wgpu_renderer.dll just deployed, and launching it is the mismatched-pair failure. Re-run with -PruneStale to remove it."
    }
}

# REN-TEMP-001M: a DLSS-featured wgpu_renderer.dll needs the NVIDIA snippet next to the
# exe (NGX searches the executable's folder). Ship the RELEASE snippet whenever the
# deployed renderer was built with the feature; without it DLSS silently falls back to
# the bilinear upscale (FeatureNotFound), which is safe but wastes the build.
$deployedDll = Join-Path $GameDir 'wgpu_renderer.dll'
# The SDK lives in the main checkout; a worktree finds it three levels up (worktrees\x)
# or, anywhere else (e.g. D:\PoseidonTrees), through git's common dir. A candidate that climbs past
# the drive root is an error for Test-Path rather than $false, hence the -ErrorAction.
$snippetRel = '.tmp-dlss-sdk\lib\Windows_x86_64\rel\nvngx_dlss.dll'
$candidates = @((Join-Path $RepoRoot "..\..\..\$snippetRel"), (Join-Path $RepoRoot $snippetRel))
$commonDir = (& git -C $RepoRoot rev-parse --git-common-dir 2>$null)
$commonPath = if ($commonDir) { Resolve-Path -LiteralPath $commonDir -ErrorAction SilentlyContinue }
if ($commonPath) { $candidates += Join-Path (Split-Path $commonPath.Path -Parent) $snippetRel }
$snippet = $candidates | Where-Object { $_ -and (Test-Path -LiteralPath $_ -ErrorAction SilentlyContinue) } | Select-Object -First 1
if ($snippet -and (Test-Path -LiteralPath $deployedDll))
{
    $dllBytes = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($deployedDll))
    if ($dllBytes.Contains('NVSDK_NGX'))
    {
        Copy-Item -LiteralPath $snippet -Destination (Join-Path $GameDir 'nvngx_dlss.dll') -Force
        Write-Host "  + nvngx_dlss.dll          (DLSS snippet, release)"
    }
}

# Record what is now installed, in the format the existing file already used:
# "<branch> <commit> <timestamp> <who>". The next deploy READS this, so an unstamped install is
# an install the guard above cannot protect.
$stampLine = "{0} {1}{3} {2} deploy-ps1 {4}" -f $branch, $commit, (Get-Date -Format 'yyyy-MM-dd_HH:mm'), $dirtyTag, $canaryTag
Set-Content -LiteralPath $stampPath -Value $stampLine -Encoding utf8
Write-Host "Stamped: $stampLine"

Write-Host "`nDone. Launch: $(Join-Path $GameDir 'OpenPoseidon.exe')" -ForegroundColor Green

# ColdWarAssault.exe is the RETAIL binary and this script deliberately never touches it, so it
# only ever gets older. It also sits in the same folder, sorts first alphabetically, and is the
# name anyone who has played the game reaches for -- and it launches and runs, just as whatever
# build it happens to be. On 2026-08-23 that cost a debugging round: a fix was reported as not
# working, from a binary a day and several fixes behind the one just installed.
#
# Named here rather than deleted: it is the retail game's own file and removing it is not this
# script's business.
$retail = Join-Path $GameDir 'ColdWarAssault.exe'
if (Test-Path -LiteralPath $retail)
{
    $retailAge = [int]((Get-Date) - (Get-Item -LiteralPath $retail).LastWriteTime).TotalHours
    if ($retailAge -gt 1)
    {
        Write-Host ("  NOTE: ColdWarAssault.exe in the same folder is {0} h older and is NOT this build. " -f $retailAge) -ForegroundColor Yellow -NoNewline
        Write-Host "Launching it tests nothing you just deployed." -ForegroundColor Yellow
    }
}
