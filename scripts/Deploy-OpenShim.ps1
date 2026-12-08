<#
.SYNOPSIS
    Deploys the built shim to a Battlezone 98 Redux install.

.DESCRIPTION
    winmm.dll and openshim/patches.json must move together. The DLL carries the
    patch list by name; patches.json carries the address and guard bytes for
    each name. Deploying only the DLL leaves every new patch resolving to
    address 0, where it is silently skipped -- the only symptom is one [SKIP]
    line in openshim.log among forty, which is exactly how a shipped sun-flash
    opt-out spent a test run doing nothing.

    Both files are backed up with a timestamp before being overwritten, and the
    deployed patches.json is checked against the repo copy afterwards so a
    partial copy cannot pass silently.

.PARAMETER GameDir
    Battlezone 98 Redux install directory. Defaults to the GOG test install.

.PARAMETER Configuration
    Build configuration to deploy from. Defaults to Release.

.EXAMPLE
    .\Deploy-OpenShim.ps1
#>
[CmdletBinding()]
param(
    [string]$GameDir = "C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux",
    [ValidateSet('Release', 'Debug')]
    [string]$Configuration = 'Release'
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'

# Three binaries now, and they are a set. winmm.dll is the bootstrap;
# bzloader.dll is the plugin host it starts; plugins/openshim.dll is the
# runtime that host loads. Deploying winmm.dll alone gives a game with the
# pre-main seams armed and no OpenShim at all -- which boots, which is exactly
# why it has to be impossible to do by accident.
$pairs = @(
    @{ Source = Join-Path $repoRoot "bin\$Configuration\winmm.dll";            Target = Join-Path $GameDir 'winmm.dll';            Project = 'BZROpenShim.vcxproj' },
    @{ Source = Join-Path $repoRoot "bin\$Configuration\bzloader.dll";         Target = Join-Path $GameDir 'bzloader.dll';         Project = 'BZLoader.vcxproj' },
    @{ Source = Join-Path $repoRoot "bin\$Configuration\plugins\openshim.dll"; Target = Join-Path $GameDir 'plugins\openshim.dll'; Project = 'Plugin_OpenShim.vcxproj' },
    @{ Source = Join-Path $repoRoot 'scripts\patches.json';                     Target = Join-Path $GameDir 'openshim\patches.json' },
    @{ Source = Join-Path $repoRoot 'scripts\early_addresses.ini';              Target = Join-Path $GameDir 'openshim\early_addresses.ini' }
)

# Renderer resources move with the DLL by the same rule as patches.json: a new
# DLL paired with stale Enhanced shaders must fail loudly, not silently.
$renderSourceDir = Join-Path $repoRoot 'resources\renderer\enhanced'
$renderTargetDir = Join-Path $GameDir 'openshim\renderer\enhanced'
$uiSourceDir = Join-Path $repoRoot 'resources\ui\custom_widgets'
$uiTargetDir = Join-Path $GameDir 'openshim\ui'
# Where the UI images lived before openshim\ui; OpenShim's copies there are removed.
$uiLegacyDir = Join-Path $GameDir 'BZ_ASSETS_CORE\common\ui\CustomWidgets'

foreach ($pair in $pairs) {
    if (-not (Test-Path -LiteralPath $pair.Source)) {
        throw "Missing build output: $($pair.Source). Build $Configuration|Win32 first."
    }
}

# Each DLL must be newer than every file its own project compiles. Building
# BZROpenShim.vcxproj alone refreshes winmm.dll and leaves an old
# plugins\openshim.dll behind, which deployed and spent a whole A/B testing
# code from before the change. Headers are not checked: a project lists
# headers it never includes, and MSBuild rightly skips relinking for those.
$stale = foreach ($pair in $pairs | Where-Object { $_.Project }) {
    [xml]$project = Get-Content -LiteralPath (Join-Path $repoRoot $pair.Project)
    $built = (Get-Item -LiteralPath $pair.Source).LastWriteTimeUtc
    $newer = $project.Project.ItemGroup |
        ForEach-Object { $_.ClCompile; $_.ResourceCompile } |
        Where-Object { $_ } |
        ForEach-Object { Join-Path $repoRoot $_.Include } |
        Where-Object { (Test-Path -LiteralPath $_) -and (Get-Item -LiteralPath $_).LastWriteTimeUtc -gt $built } |
        Select-Object -First 1
    if ($newer) { "$($pair.Source) is older than $newer" }
}
if ($stale) {
    throw "Stale build output; build BZROpenShim.sln ($Configuration|Win32) first:`n$($stale -join "`n")"
}

foreach ($pair in $pairs) {
    $targetDir = Split-Path -Parent $pair.Target
    if (-not (Test-Path -LiteralPath $targetDir)) {
        New-Item -ItemType Directory -Force -Path $targetDir | Out-Null
    }
    if (Test-Path -LiteralPath $pair.Target) {
        Copy-Item -LiteralPath $pair.Target -Destination "$($pair.Target).bak-$stamp" -Force
    }
    Copy-Item -LiteralPath $pair.Source -Destination $pair.Target -Force
    $info = Get-Item -LiteralPath $pair.Target
    Write-Host ("deployed {0,-14} {1,9:N0} bytes" -f $info.Name, $info.Length)
}

# The load chain has to be whole. A missing link degrades silently to "the
# game runs without OpenShim", which reads like a feature regression rather
# than a deployment failure.
$chain = @(
    (Join-Path $GameDir 'winmm.dll'),
    (Join-Path $GameDir 'bzloader.dll'),
    (Join-Path $GameDir 'plugins\openshim.dll')
)
foreach ($link in $chain) {
    if (-not (Test-Path -LiteralPath $link -PathType Leaf)) {
        throw "Load chain incomplete after deployment: $link is missing"
    }
}
Write-Host ("load chain verified: winmm.dll -> bzloader.dll -> plugins\openshim.dll")

# Keep each deployed DLL's PDB, keyed by the DLL's hash, outside the build
# tree: a worktree removed after a deploy took the only PDB with it, and a
# crash address in that DLL could not be named. scripts\Resolve-CrashAddress.ps1
# finds the PDB again from the deployed DLL. PDBs are never deployed.
# Archiving never fails a deploy: the DLLs are already in place by now.
try {
$symbolRoot = if ($env:BZR_SYMBOL_STORE) { $env:BZR_SYMBOL_STORE } else { Join-Path $env:LOCALAPPDATA 'BZRSymbols' }
foreach ($pair in $pairs | Where-Object { $_.Project }) {
    $pdb = [IO.Path]::ChangeExtension($pair.Source, '.pdb')
    if (-not (Test-Path -LiteralPath $pdb)) {
        Write-Warning "No PDB next to $($pair.Source); crashes in this build cannot be symbolized."
        continue
    }
    $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $pair.Source).Hash
    $dir = Join-Path $symbolRoot ("{0}\{1}" -f [IO.Path]::GetFileNameWithoutExtension($pair.Source), $hash)
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    Copy-Item -LiteralPath $pair.Source, $pdb -Destination $dir -Force
    $commit = (& git -C $repoRoot rev-parse HEAD 2>$null)
    if (& git -C $repoRoot status --porcelain --untracked-files=no 2>$null) { $commit = "$commit (dirty tree)" }
    Set-Content -LiteralPath (Join-Path $dir 'commit.txt') -Value $commit
}
Write-Host ("symbols archived under {0}" -f $symbolRoot)
} catch {
    Write-Warning "Symbol archive skipped: $($_.Exception.Message)"
}

# Verify rather than trust: every patch name the repo declares must be present
# in the deployed json, or the DLL will resolve it to address 0.
$repoJson = Get-Content -Raw -LiteralPath (Join-Path $repoRoot 'scripts\patches.json') | ConvertFrom-Json
$gameJson = Get-Content -Raw -LiteralPath (Join-Path $GameDir 'openshim\patches.json') | ConvertFrom-Json

$missing = @()
foreach ($group in 'patches', 'globals', 'static_pointers') {
    $repoNames = @($repoJson.$group | ForEach-Object { $_.name })
    $gameNames = @($gameJson.$group | ForEach-Object { $_.name })
    $missing += $repoNames | Where-Object { $gameNames -notcontains $_ }
}

if ($missing.Count -gt 0) {
    throw "Deployed patches.json is missing: $($missing -join ', ')"
}

# The early-address INI is generated from patches.json; the DLL reads it before
# patches.json loads, so a stale copy must fail loudly too.
$repoEarly = Join-Path $repoRoot 'scripts\early_addresses.ini'
$gameEarly = Join-Path $GameDir 'openshim\early_addresses.ini'
if ((Get-FileHash -LiteralPath $repoEarly -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath $gameEarly -Algorithm SHA256).Hash) {
    throw "Deployed early_addresses.ini differs from the repo copy: $gameEarly"
}

# Deploy the OpenShim-owned Enhanced renderer resources (winmm.dll and these
# files must move together; the DLL validates the version marker at startup).
if (-not (Test-Path -LiteralPath (Join-Path $renderSourceDir 'resources.version'))) {
    throw "Missing renderer resource manifest: $renderSourceDir\resources.version"
}
New-Item -ItemType Directory -Force -Path $renderTargetDir | Out-Null
Copy-Item -Path (Join-Path $renderSourceDir '*') -Destination $renderTargetDir -Force
$deployedVersion = Get-Content -Raw -LiteralPath (Join-Path $renderTargetDir 'resources.version')
Write-Host ("renderer resources deployed: {0} files, resources.version={1}" -f
    @((Get-ChildItem -LiteralPath $renderTargetDir).Count, $deployedVersion.Trim()))

# Asset-pack identity manifest -- ships with the full suite (resources/openshim)
# and lands at <Game>/openshim/OpenShimAssets.ini where the runtime expects it.
# Standalone DLL-only installs intentionally do not receive this file.
$assetManifestSource = Join-Path $repoRoot 'resources\openshim\OpenShimAssets.ini'
$assetManifestTarget = Join-Path $GameDir 'openshim\OpenShimAssets.ini'
if (Test-Path -LiteralPath $assetManifestSource) {
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $assetManifestTarget) | Out-Null
    Copy-Item -LiteralPath $assetManifestSource -Destination $assetManifestTarget -Force
    Write-Host ("asset manifest deployed: {0}" -f $assetManifestTarget)
} else {
    Write-Host "asset manifest not found at $assetManifestSource -- skipping (DLL-only deploy)"
}

# The native Settings/Keybind pages assemble these passive tiles at runtime:
# one flat fill per surface, in colours sampled from the stock UI art. Keep
# them with the DLL so a clean install cannot silently fall back to
# missing-texture panels.
$uiFiles = @(
    'osh_preview_white.png',
    'osh_reticle_center.png', 'osh_menu_theme_center.png',
    'uiline.png', 'uiplate.png', 'uibtn.png', 'uibtnhv.png',
    'osh_career_center.png',
    'osh_prelobby_center.png',
    'osh_lan_center.png',
    'osh_bans_center.png',
    'osh_database_center.png',
    'osh_skirmish_center.png',
    'osh_options_center.png',
    'osh_hub_center.png',
    'osh_category_center.png',
    'osh_tile_hv.png',
    'osh_tile_ck.png',
    'osh_value_hv.png',
    'osh_value_ck.png',
    'osh_keys_center.png',
    'osh_key_hv.png',
    'osh_key_ck.png',
    'osh_tool_hv.png',
    'osh_tool_ck.png',
    'osh_bd_win.png',
    'osh_bd_fail.png',
    'osh_ch_fail.png',
    'odyssey.ogv'
)
New-Item -ItemType Directory -Force -Path $uiTargetDir | Out-Null
foreach ($name in $uiFiles) {
    $source = Join-Path $uiSourceDir $name
    $target = Join-Path $uiTargetDir $name
    if (-not (Test-Path -LiteralPath $source)) {
        throw "Missing OpenShim UI resource: $source"
    }
    Copy-Item -LiteralPath $source -Destination $target -Force
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $source).Hash -ne
        (Get-FileHash -Algorithm SHA256 -LiteralPath $target).Hash) {
        throw "UI resource verification failed: $name"
    }
}
Write-Host ("UI resources deployed: {0} files" -f $uiFiles.Count)
# Stale copies under the old bare names would shadow or confuse the new ones.
# Only OpenShim's own files go; the folder goes only if that empties it.
if (Test-Path -LiteralPath $uiLegacyDir -PathType Container) {
    foreach ($name in @($uiFiles) + 'openshim_widgets.sha256') {
        Remove-Item -LiteralPath (Join-Path $uiLegacyDir $name) -Force -ErrorAction SilentlyContinue
    }
    if (-not (Get-ChildItem -LiteralPath $uiLegacyDir -Force | Select-Object -First 1)) {
        Remove-Item -LiteralPath $uiLegacyDir -Force
    }
}

Write-Host ""
Write-Host "patches.json verified: all $(@($repoJson.patches).Count + @($repoJson.globals).Count + @($repoJson.static_pointers).Count) declared names present."
Write-Host "Backups written with suffix .bak-$stamp"

# Advisory only: a stale loose copy in addon\ (or an enabled addon mod) silently
# replaces the active Campaign Reimagined file of the same name, so a fixed CR
# file never loads after a deploy. This never fails the deploy.
$shadowCheck = Join-Path $PSScriptRoot 'Find-ShadowedModFiles.ps1'
if (Test-Path -LiteralPath $shadowCheck) {
    & $shadowCheck -GameDir $GameDir -Quiet
    if ($LASTEXITCODE -eq 1) {
        Write-Warning "Files in the active mod are overridden by different copies in addon\ or an enabled addon mod. Run scripts\Find-ShadowedModFiles.ps1 for the list."
    }
}

# Advisory only, like the check above. The load chain imports MSVCP140.dll and
# VCRUNTIME140.dll; without the x86 VC++ 2015-2022 runtime the game exits at
# launch before openshim.log exists. Same test as Get-MissingVcRuntime in
# install_windows.ps1: the 32-bit system folder or an app-local copy.
$crtDir = Join-Path $env:SystemRoot $(if ([Environment]::Is64BitOperatingSystem) { 'SysWOW64' } else { 'System32' })
$missingCrt = foreach ($dll in 'msvcp140.dll', 'vcruntime140.dll') {
    if (-not (Test-Path -LiteralPath (Join-Path $crtDir $dll)) -and
        -not (Test-Path -LiteralPath (Join-Path $GameDir $dll))) { $dll }
}
if ($missingCrt) {
    Write-Warning "Missing $($missingCrt -join ', '): install the x86 Visual C++ 2015-2022 Redistributable (winget install --id Microsoft.VCRedist.2015+.x86 -e) or the game will exit silently at launch."
}
