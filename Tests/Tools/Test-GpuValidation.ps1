#Requires -Version 7
# Real-RHI regression. Use an idle, dedicated test host. Every run owns a fresh package namespace.
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $Project,
    [Parameter(Mandatory)] [string] $Engine
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$Project = (Resolve-Path -LiteralPath $Project).Path
$root = Split-Path -Parent $Project
$editor = (Resolve-Path -LiteralPath (Join-Path $Engine 'Engine/Binaries/Win64/UnrealEditor-Cmd.exe')).Path
$sample = Join-Path $PSScriptRoot '../../DreamSource/FX/Samples/NS_DreamFXGpuSmoke.dfs'
$id = [guid]::NewGuid().ToString('N')
$dir = Join-Path $root "Saved/DreamFX/S03/$id"
$namespace = "DreamFXAutomation/S03_$id"
$asset = Join-Path $root "Content/$namespace/Smoke.uasset"
if ((Test-Path -LiteralPath $dir) -or (Test-Path -LiteralPath (Split-Path -Parent $asset))) {
    throw 'S03 refuses to reuse an existing directory.'
}
$null = New-Item -Path $dir -ItemType Directory
Write-Host "S03 evidence $dir"
Write-Host "S03 package $asset"

function Replace-SampleToken([string] $Text, [string] $Find, [string] $Replacement) {
    if ($Text.Split($Find, [System.StringSplitOptions]::None).Count -ne 2) {
        throw "S03 fixture changed, expected exactly one '$Find'."
    }
    return $Text.Replace($Find, $Replacement)
}
$good = Replace-SampleToken (Get-Content -LiteralPath $sample -Encoding utf8 -Raw) `
    'Name="Samples/NS_DreamFXGpuSmoke", Root="Plugin.DreamFX"' "Name=`"$namespace/Smoke`", Root=`"Game`""
$badA = Replace-SampleToken $good 'VelocityStrength = 180.0' 'VelocityStrength = hlsl { DfxMissingAlpha() }'
$badB = Replace-SampleToken $badA 'DfxMissingAlpha' 'DfxMissingBravo'
$disabled = Replace-SampleToken $good 'SimTarget          = GPU;' 'SimTarget = GPU; Enabled = false;'
$cpu = Replace-SampleToken $good 'SimTarget          = GPU;' 'SimTarget = CPU;'

function Get-PackageSignature {
    $file = Get-Item -LiteralPath $asset
    return '{0}/{1}' -f (Get-FileHash -LiteralPath $asset -Algorithm SHA256).Hash, $file.LastWriteTimeUtc.Ticks
}

function Invoke-GpuCase {
    param(
        [string] $Name, [string] $Source, [string] $ExpectedMap,
        [string] $Symbol = '', [switch] $Ordinary, [switch] $NullRhi, [switch] $NoForce
    )
    $sourceFile = Join-Path $dir 'Smoke.dfs'
    $log = Join-Path $dir "$Name.log"
    Set-Content -LiteralPath (Join-Path $dir "$Name.dfs") -Encoding utf8 -NoNewline -Value $Source
    Set-Content -LiteralPath $sourceFile -Encoding utf8 -NoNewline -Value $Source
    $entry = if ($Ordinary) { 'DreamFXSafeBuild' } else { 'DreamFXStrictGpuBuild' }
    $arguments = @($Project, "-run=$entry", "-File=$sourceFile", "-abslog=$log",
        '-unattended', '-nopause', '-nop4', '-nosplash', '-NoSound', '-NoDreamFXEditor')
    if (!$NoForce) { $arguments += '-Force' }
    if (!$Ordinary) { $arguments += '-StrictGpu' }
    if ($NullRhi) { $arguments += '-NullRHI' }
    else { $arguments += @('-AllowCommandletRendering', '-RenderOffscreen', '-d3d12') }

    $expectSuccess = $Ordinary -or $ExpectedMap -eq 'Passed'
    if (!$expectSuccess) { $before = Get-PackageSignature }
    Write-Host "S03 $Name  $log"
    Assert-DreamFXOffline -ProjectFile $Project
    $null = & $editor @arguments 2>&1
    $processExit = $LASTEXITCODE
    if (!$expectSuccess -and (Get-PackageSignature) -ne $before) {
        throw "$Name changed the last good package or its provenance. See $log"
    }
    $lines = @(Get-Content -LiteralPath $log -Encoding utf8)
    $completions = @($lines | Select-String -Pattern "Commandlet ${entry}Commandlet_\d+ finished execution \(result (-?\d+)\)")
    if (!$completions.Count -or ($lines -match 'Fatal error:|Unhandled Exception:|Assertion failed:') -or
        !($lines -match 'LogExit: Exiting\.')) {
        throw "$Name did not finish cleanly (process exit $processExit). See $log"
    }
    $result = [int] $completions[-1].Matches[0].Groups[1].Value
    if (($result -eq 0) -ne $expectSuccess -or ($expectSuccess -and $processExit -notin 0, 3) -or
        (!$expectSuccess -and $processExit -eq 0)) {
        throw "$Name unexpected commandlet result $result or process exit $processExit. See $log"
    }
    $records = @($lines | Select-String -Pattern 'LogDreamFX: Display: DreamFXValidation (\{.*\})\s*$')
    if (!$records.Count) { throw "$Name did not report compile validation. See $log" }
    $report = $records[-1].Matches[0].Groups[1].Value | ConvertFrom-Json
    $expectedTranslation = if ($ExpectedMap -eq 'NotApplicable') { 'NotApplicable' } else { 'Passed' }
    $expectedRhi = if ($NullRhi) { 'NullRHI' } else { 'D3D12' }
    if ($report.system -ne "/Game/$namespace/Smoke.Smoke" -or $report.strictGpu -ne (!$Ordinary) -or
        $report.rhi -ne $expectedRhi -or $report.succeeded -ne $expectSuccess -or $report.frame -ne 'NotRun' -or
        $report.cpuVm -ne 'Passed' -or $report.gpuTranslation -ne $expectedTranslation -or
        $report.shaderMap -ne $ExpectedMap) {
        throw "$Name unexpected validation $($records[-1].Line)"
    }
    if ($ExpectedMap -eq 'NotApplicable') {
        if ($report.gpuScripts.Count -ne 0 -or ($Name -eq 'Disabled' -and $report.disabledGpuEmitters -notcontains 'Motes')) {
            throw "$Name checked the wrong emitter. See $log"
        }
    } else {
        if ($report.gpuScripts.Count -ne 1) { throw "$Name expected one GPU script. See $log" }
        $row = $report.gpuScripts[0]
        if ($row.emitter -ne 'Motes' -or !$row.script -or $row.script -eq 'None' -or $row.hlslChars -le 0 -or
            $row.gpuTranslation -ne 'Passed' -or $row.shaderMap -ne $ExpectedMap) {
            throw "$Name did not attribute the compute script. See $log"
        }
        if ($ExpectedMap -eq 'Passed' -and (!$report.target -or !$row.valid -or !$row.complete -or !$row.current -or
            !$row.finished -or $row.permutations -lt 1 -or $row.platform -ne $report.target -or $row.errors.Count -or
            $row.idMismatches.Count -ne 0)) {
            throw "$Name lacks a complete, current target ShaderMap. See $log"
        }
        if ($row.initialIdMismatches.Count) {
            if ($ExpectedMap -ne 'Passed' -or $row.initialIdMismatches -notcontains 'map.resource') {
                throw "$Name unexpectedly retried a failed compute script. See $log"
            }
            Write-Host "S03 $Name converged after $($row.initialIdMismatches -join ', ')"
        }
        if ($Symbol) {
            $other = if ($Symbol -ceq 'DfxMissingAlpha') { 'DfxMissingBravo' } else { 'DfxMissingAlpha' }
            if (!($row.errors -cmatch $Symbol) -or ($row.valid -and $row.complete) -or
                !($report.newShaderErrors -cmatch $Symbol) -or ($row.errors -cmatch $other) -or
                ($report.newShaderErrors -cmatch $other) -or $row.diagnosticRetry -notin 'NotRun', 'RecoveredErrors') {
                throw "$Name missing or mismatched raw shader error for $Symbol. See $log"
            }
            Write-Host "S03 $Name diagnostic retry $($row.diagnosticRetry)"
        } elseif ($row.diagnosticRetry -ne 'NotRun') {
            throw "$Name unexpectedly recompiled for diagnostics. See $log"
        }
    }
    $signature = Get-PackageSignature
    Write-Host "S03 $Name checked $signature"
    return $report
}

. (Join-Path $PSScriptRoot '../../.skill/dfx-lib.ps1')
$writer = Enter-DreamFXWriter -ProjectFile $Project
try {
    $null = Invoke-GpuCase 'Good' $good 'Passed'
    $null = Invoke-GpuCase 'Unchanged' $good 'Passed' -NoForce
    $first = Invoke-GpuCase 'Bad1' $badA 'Failed' 'DfxMissingAlpha'
    $second = Invoke-GpuCase 'Bad2' $badA 'Failed' 'DfxMissingAlpha'
    $changed = Invoke-GpuCase 'Changed' $badB 'Failed' 'DfxMissingBravo'
    if ($first.gpuScripts[0].errors.Count -ne $second.gpuScripts[0].errors.Count -or
        $second.gpuScripts[0].errors.Count -ne $changed.gpuScripts[0].errors.Count -or
        ($changed.gpuScripts[0].errors -match 'DfxMissingAlpha')) {
        throw "S03 could not establish equal counts with a replaced diagnostic. See $dir"
    }
    # Revisit a warmed translation after a different failure at the same script path.
    # A replay of the last error by package or script would name Bravo here.
    $warm = Invoke-GpuCase 'WarmOriginal' $badA 'Failed' 'DfxMissingAlpha'
    if ($warm.gpuScripts[0].script -ne $first.gpuScripts[0].script -or
        $warm.gpuScripts[0].hlslChars -ne $first.gpuScripts[0].hlslChars -or
        $warm.gpuScripts[0].errors.Count -ne $first.gpuScripts[0].errors.Count) {
        throw "S03 warm failure no longer matches the original compute script. See $dir"
    }
    $null = Invoke-GpuCase 'Recovered' $good 'Passed'
    $null = Invoke-GpuCase 'StrictNull' $good 'Unavailable' -NullRhi
    $null = Invoke-GpuCase 'Cpu' $cpu 'NotApplicable'
    $null = Invoke-GpuCase 'Disabled' $disabled 'NotApplicable'
    $null = Invoke-GpuCase 'OrdinaryNull' $good 'Unavailable' -NullRhi -Ordinary
    Write-Host 'S03: OK'
} finally {
    Exit-DreamFXWriter $writer
}
