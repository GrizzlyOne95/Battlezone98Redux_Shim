$ErrorActionPreference = 'Stop'
# Issue #1965: verify that BZRHarness catches mismatched OpenShim DLL and
# renderer files (especially 1.0.0.96 DLL + 1.0.0.97+ 2-float4 terrain program).
$env:BZR_LAUNCH_LOCK_HELD = "$PID-nolaunch"
$GameRoot = $null
. "$PSScriptRoot\BZRHarness.ps1"

function Assert-Eq($actual, $expected, $label) {
    if ($actual -ne $expected) { throw "FAIL [$label]: expected '$expected', got '$actual'" }
}
function Assert-NonNull($val, $label) {
    if (-not $val) { throw "FAIL [$label]: expected non-empty diagnostic, got null/empty" }
}
function Assert-Null($val, $label) {
    if ($null -ne $val) { throw "FAIL [$label]: expected null, got '$val'" }
}

# 1. Pure compatibility checks
Assert-Null (Test-BZRRendererCompatibility -DllVersion ([version]'1.0.0.103') -WinmmVersion ([version]'1.0.0.103') -WaveParamCount 2 -HasTerrainProgram $true -HasResourcesVersion $true) 'matching 1.0.0.103 + 2 float4'
Assert-Null (Test-BZRRendererCompatibility -DllVersion ([version]'1.0.0.96') -WinmmVersion ([version]'1.0.0.96') -WaveParamCount 9 -HasTerrainProgram $true -HasResourcesVersion $true) 'matching 1.0.0.96 + 9 float4'
Assert-Null (Test-BZRRendererCompatibility -DllVersion ([version]'1.0.0.103') -WinmmVersion $null -WaveParamCount 2 -HasTerrainProgram $true -HasResourcesVersion $true) 'no winmm.dll still passes'

Assert-NonNull (Test-BZRRendererCompatibility -DllVersion ([version]'1.0.0.96') -WinmmVersion ([version]'1.0.0.96') -WaveParamCount 2 -HasTerrainProgram $true -HasResourcesVersion $true) '1.0.0.96 DLL + 2 float4 (#1965)'
Assert-NonNull (Test-BZRRendererCompatibility -DllVersion ([version]'1.0.0.103') -WinmmVersion ([version]'1.0.0.103') -WaveParamCount 9 -HasTerrainProgram $true -HasResourcesVersion $true) '1.0.0.103 DLL + 9 float4'
Assert-NonNull (Test-BZRRendererCompatibility -DllVersion ([version]'1.0.0.103') -WinmmVersion ([version]'1.0.0.96') -WaveParamCount 2 -HasTerrainProgram $true -HasResourcesVersion $true) 'winmm vs openshim version mismatch'
Assert-NonNull (Test-BZRRendererCompatibility -DllVersion ([version]'1.0.0.103') -WinmmVersion ([version]'1.0.0.103') -WaveParamCount 2 -HasTerrainProgram $true -HasResourcesVersion $false) 'missing resources.version'

# 2. Parser check on the real repo terrain program + synthetic 9-param block
$repoProgram = Join-Path (Split-Path -Parent $PSScriptRoot) 'resources\renderer\enhanced\openshim_enhanced_terrain.program'
Assert-Eq (Get-BZRTerrainWaveParamCount -ProgramPath $repoProgram) 2 'repo terrain program has 2 wave params'

$tmp = Join-Path ([IO.Path]::GetTempPath()) ("bzr_1965_test_" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $tmp | Out-Null
try {
    # Stock install (no plugins\openshim.dll) passes
    Assert-BZRMatchingRendererFiles -GameRoot $tmp

    # Synthetic 9-param terrain program parses to 9
    $enh = Join-Path $tmp 'openshim\renderer\enhanced'
    New-Item -ItemType Directory -Path $enh -Force | Out-Null
    $prog = Join-Path $enh 'openshim_enhanced_terrain.program'
    Set-Content -LiteralPath $prog -Value @"
shared_params OSE_LegacyTerrainWaveParams
{
    shared_param_named ogWaveConfig float4 0 1 0 0
    shared_param_named ogWaveMap float4 0 0 0 0
    shared_param_named ogWave0 float4 0 0 0 0
    shared_param_named ogWave1 float4 0 0 0 0
    shared_param_named ogWave2 float4 0 0 0 0
    shared_param_named ogWave3 float4 0 0 0 0
    shared_param_named ogWave4 float4 0 0 0 0
    shared_param_named ogWave5 float4 0 0 0 0
    shared_param_named ogWave6 float4 0 0 0 0
}
"@
    Assert-Eq (Get-BZRTerrainWaveParamCount -ProgramPath $prog) 9 'synthetic 9-param block parses to 9'

    # End-to-end check with a real DLL if GOG install is present: missing resources.version throws,
    # and -AllowRendererMismatch bypasses it.
    $gogDll = 'C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux\plugins\openshim.dll'
    if (Test-Path -LiteralPath $gogDll) {
        $pluginsDir = Join-Path $tmp 'plugins'
        New-Item -ItemType Directory -Path $pluginsDir -Force | Out-Null
        Copy-Item -LiteralPath $gogDll -Destination (Join-Path $pluginsDir 'openshim.dll')
        $threw = $false
        try { Assert-BZRMatchingRendererFiles -GameRoot $tmp } catch { $threw = $true }
        if (-not $threw) { throw 'FAIL [end-to-end mismatch]: expected Assert-BZRMatchingRendererFiles to throw' }
        Assert-BZRMatchingRendererFiles -GameRoot $tmp -AllowRendererMismatch
    }
} finally {
    Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host '[PASS] BZRHarness renderer version/wave-param mismatch guard passed all checks.'
