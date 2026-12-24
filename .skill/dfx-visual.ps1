# Dot-sourced by dfx.ps1 for preview and visual-diff. The regular driver uses
# NullRHI. A capture needs its own rendering process, log and output directory.
function Invoke-DreamFXCapture {
    param([string]$System, [string]$Destination)

    if ($System -notmatch '^/[\p{L}\p{M}\p{N}_-]+(/[\p{L}\p{M}\p{N}_-]+)+$') {
        throw "Use a long Niagara package name such as /Game/Effects/NS_Sparks. Got '$System'."
    }
    if (Test-Path -LiteralPath $Destination) { throw "Choose a fresh output directory: $Destination" }
    [void][IO.Directory]::CreateDirectory($Destination)
    $log = Join-Path $Destination 'engine.log'
    $flags = @(
        $uproject, '-run=DreamFXCapture', '-AllowCommandletRendering', '-RenderOffscreen',
        '-unattended', '-nosound', '-nop4', '-nopause', '-nosplash', '-NoLiveCoding',
        '-NoDreamShaderEditorBridge', '-NoDreamMCP', "-abslog=$log", "-Asset=$System", "-OutDir=$Destination"
    )
    foreach ($option in 'Frames','Warmup','Stride','Step','Width','Height','Center','Distance','Yaw','Pitch','FOV','Background','Seed') {
        if ($visualOptions.ContainsKey($option)) {
            $flags += ('-{0}={1}' -f $option, [Convert]::ToString($visualOptions[$option], [Globalization.CultureInfo]::InvariantCulture))
        }
    }
    Write-Host "dfx: rendering $System to $Destination"
    & $editorCmd @flags 2>&1 | ForEach-Object {
        if ($Raw -or "$_" -match 'LogDreamFXCapture|Fatal error:|Assertion failed:') { Write-Host "$_" }
    }
    $code = $LASTEXITCODE
    $manifest = Join-Path $Destination 'capture.json'
    if ($code -ne 0 -or -not (Test-Path -LiteralPath $manifest -PathType Leaf)) {
        throw "Capture did not complete (exit $code). See $log"
    }
    $data = Get-Content -LiteralPath $manifest -Encoding utf8 -Raw | ConvertFrom-Json
    if ($data.ok -ne $true -or $data.asset -cne $System -or $data.frames.Count -ne $Frames) {
        throw "Incomplete capture. See $manifest"
    }
}

function Invoke-DreamFXVisual {
    param([hashtable]$Options)

    $visualOptions = $Options
    $offline = $Command -eq 'visual-diff'
    $common = 'Command','Target','Baseline','Control','Out','Python','Video','Tiles','Noise','MaxMAE','MaxChanged','MinOverlap'
    $capture = 'Project','Engine','Frames','Warmup','Stride','Step','Width','Height','Center','Distance',
               'Yaw','Pitch','FOV','Background','Seed','CaptureOnly','ReferenceAsset','Raw'
    foreach ($key in $Options.Keys) {
        if ($key -notin $common -and ($offline -or $key -notin $capture)) { throw "Unexpected option -$key for $Command." }
    }
    if (-not $Target) { throw "$Command needs a target." }
    if ($offline -and !$Baseline) { throw 'visual-diff needs -Baseline <capture directory>.' }
    if ($ReferenceAsset -and ($Baseline -or $Control)) { throw 'Use -ReferenceAsset or existing captures.' }
    if ($Control -and !$Baseline) { throw '-Control requires -Baseline.' }
    if ($CaptureOnly -and ($Baseline -or $ReferenceAsset)) { throw 'Remove -CaptureOnly to compare captures.' }

    if (!$CaptureOnly) {
        $pythonCmd = (Get-Command -Name $Python -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
    }
    if ($Baseline) { $Baseline = (Resolve-Path -LiteralPath $Baseline).Path }
    if ($Control) { $Control = (Resolve-Path -LiteralPath $Control).Path }
    $runId = (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + [guid]::NewGuid().ToString('N').Substring(0, 8)
    if ($Out) { $Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out) }
    if ($offline) {
        $candidate = (Resolve-Path -LiteralPath $Target).Path
        if (!$Out) { $Out = Join-Path $candidate "comparison-$runId" }
        $reportDir = $Out
    } else {
        $uproject = Resolve-Uproject -Explicit $Project -StartAt (Split-Path -Parent $PSScriptRoot)
        $engineRoot = Resolve-EngineRoot -Explicit $Engine -UprojectPath $uproject
        $editorCmd = Join-Path $engineRoot 'Engine/Binaries/Win64/UnrealEditor-Cmd.exe'
        if (!(Test-Path -LiteralPath $editorCmd -PathType Leaf)) { throw "Missing $editorCmd" }
        if (!$Out) { $Out = Join-Path (Split-Path -Parent $uproject) "Saved/DreamFX/Previews/$runId" }
        if (Test-Path -LiteralPath $Out) { throw "Choose a fresh output directory: $Out" }
        $candidate = $Out
        if ($ReferenceAsset) {
            $Baseline = Join-Path $Out 'reference'
            $Control = Join-Path $Out 'replay'
            $candidate = Join-Path $Out 'current'
            Invoke-DreamFXCapture $ReferenceAsset $Baseline
            Invoke-DreamFXCapture $ReferenceAsset $Control
        }
        Invoke-DreamFXCapture $Target $candidate
        if ($CaptureOnly) { return 0 }
        $reportDir = Join-Path $Out 'review'
    }
    $analyzer = Join-Path $PSScriptRoot '../Tools/Visual/dfx_visual.py'
    $flags = @('-B', $analyzer, $candidate, '--out', $reportDir)
    if ($Video) { $flags += '--video' }
    if ($Baseline) { $flags += @('--baseline', $Baseline) }
    if ($Control) { $flags += @('--control', $Control) }
    $limits = @{Tiles='--tiles'; Noise='--noise'; MaxMAE='--max-mae'; MaxChanged='--max-changed'; MinOverlap='--min-overlap'}
    foreach ($key in $limits.Keys) {
        if ($Options.ContainsKey($key)) {
            $flags += @($limits[$key], [Convert]::ToString($Options[$key], [Globalization.CultureInfo]::InvariantCulture))
        }
    }
    & $pythonCmd @flags 2>&1 | ForEach-Object { Write-Host "$_" }
    $code = $LASTEXITCODE
    return $code
}
