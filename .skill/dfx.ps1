<#
.SYNOPSIS
    Headless driver for the DreamFX commandlet.

.DESCRIPTION
    Wraps `UnrealEditor-Cmd.exe <project> -run=DreamFX …` so an agent can build and inspect
    DreamFXLang sources without opening the editor, and gets a clean verdict back instead of
    several hundred lines of engine boot spam.

    On top of the raw commandlet it adds:
      * engine resolution from the .uproject's EngineAssociation (no hard-coded path),
      * project discovery by walking up from the source file or the working directory,
      * de-duplication of the doubled `LogInit: Display: LogDreamFX:` echo,
      * a report of every asset the run wrote, classified against git so a throw-away probe
        asset is distinguishable from a tracked asset the run just overwrote,
      * `-CleanNew`, which deletes only the assets this run created that were untracked.

    Exit code is the commandlet's own: 0 when there were no errors, otherwise the error count.

    Any command that writes assets -- `build` above all -- wants the editor CLOSED. Both processes
    save the same packages otherwise. Writers and native requests require exclusive access
    to this project. Use the Bridge for a running editor.

.EXAMPLE
    ./dfx.ps1 build DreamSource/FX/Samples/NS_Spark.dfs -Force

.EXAMPLE
    ./dfx.ps1 native request.json -Out result.json
    Run a read-only native request on a closed project. Choose a fresh result path for every run.

.EXAMPLE
    ./dfx.ps1 build DreamSource/FX/Samples/NS_Spark.dfs -Incremental
    Write only what changed since the asset's last build. A local edit-loop flag; gates build in full.

.EXAMPLE
    ./dfx.ps1 build -All

.EXAMPLE
    ./dfx.ps1 verify -All

.EXAMPLE
    ./dfx.ps1 schema GravityForce

.EXAMPLE
    ./dfx.ps1 index
    Export every module and dynamic input, with its input signature, to <FX source directory>/.dreamfx/index.db
    (DreamSource/FX/, or the legacy DFX/ while that is the only one). -Out=<file> writes JSON instead.
    One boot: this is what an editor integration reads instead of calling `schema` per module.

.EXAMPLE
    ./dfx.ps1 decompile-all -Path '/Game/FX+/Game/Explosions'
    Export every Niagara system under either path into DreamSource/FX/Decompiled/, in one editor boot.

.EXAMPLE
    ./dfx.ps1 mirror-diff -Path /Game/FX
    Check each mirror against the asset it was exported from: same text, and it compiles.

.EXAMPLE
    ./dfx.ps1 pull DreamSource/FX/Decompiled/Game/FX/NS_Spark.dfs
    Print which literals the asset's stored values disagree with -- a dry run, nothing written.

.EXAMPLE
    ./dfx.ps1 pull DreamSource/FX/Decompiled/Game/FX/NS_Spark.dfs -Asset /Game/FX/NS_Spark -Apply
    Write the ORIGINAL's values into the export that names the mirror. -Asset is how the two are
    addressed at once: the export's Name= can only ever point at one of them, and a build must keep
    pointing at the mirror while pull reads the original the values were tuned in.

.EXAMPLE
    ./dfx.ps1 info
    Print the plugin, engine and OS versions for a bug report. Starts nothing and prints no paths,
    so the output can be pasted into a public issue as it is.
#>
[CmdletBinding()]
param(
    # build  — generate assets from source
    # verify — check assets against source without writing anything
    # schema — print one module's input signature
    # list   — print every module (or, with -DynamicInputs, every dynamic input) on the search paths
    # pull   — write the asset's stored values back into the literals a text already has
    # native — run an offline native request, with writes gated by -Apply
    # info   — print the plugin, engine and OS versions for a bug report; launches nothing
    [Parameter(Mandatory, Position = 0)]
    [ValidateSet('build', 'verify', 'lint', 'decompile', 'decompile-all', 'mirror-diff', 'asset-diff', 'coverage', 'rename', 'graph', 'schema', 'list', 'index', 'corpus', 'pull', 'info', 'preview', 'visual-diff', 'restore', 'native')]
    [string]$Command,

    # build/verify: path to a .dfs (absolute, or relative to the working directory).
    # schema: a module name such as GravityForce or /Niagara/Modules/Update/Forces/GravityForce.
    [Parameter(Position = 1)]
    [string]$Target,

    # Process every source under every source root (DreamSource/FX/, or a legacy DFX/) instead of one file.
    [switch]$All,

    # Bypass the provenance-hash skip. Without it an unchanged source reports "up to date".
    [switch]$Force,

    # Require a current GPU ShaderMap for one .dfs on a D3D12 worker.
    [switch]$StrictGpu,

    # Online-quality D3D12 validation or capture for a native request in a closed project.
    [switch]$RenderNative,

    # Single .dfs build only, after a human reviewed DFX8018's report.
    [string]$AllowLossyRebuild,

    # Check the rebuild and report losses without saving packages.
    [switch]$NoSave,

    # build: rebuild the edit context for every write, as the generator did before the write scope.
    # Slower by design -- it exists so a benchmark can measure both halves on one binary.
    [switch]$NoWriteScope,

    # build: drop the edit context after every structural write, as the generator did before P3.
    # Slower by design -- same reason as above, plus it is the escape hatch if an engine version
    # stops refreshing the stack group it just changed.
    [switch]$RebuildOnStructural,

    # build: how many systems may sit between compile request and finalize (the pipeline depth).
    # 1 restores the fully serial build; 0 keeps the commandlet default.
    [int]$Window = 0,

    # build: drop the edit context after every static-switch write, as before the engine's
    # synchronous module refresh. Slower by design -- the switch-refresh round's A/B and escape hatch.
    [switch]$RebuildOnSwitch,

    # build: build .dfm graphs through the reflection backend even on an engine that exports the
    # declarations directly. This is how the stock-engine path gets exercised on MoonEngine, and how
    # the two backends' output can be diffed against each other on one machine.
    [switch]$ForceReflectionBackend,

    # build: pay the engine's per-add stack refresh again instead of one batch refresh per stack.
    # Slower by design -- the AddModule-batching round's A/B and escape hatch.
    [switch]$RebuildPerAdd,

    # build: on the stock engine, empty a stack one module at a time again instead of one graph cut.
    # Slower by design -- the stack-clear round's A/B and escape hatch.
    [switch]$ClearPerModule,

    # build: patch only what changed since the asset's last build, falling back to the full rebuild
    # when the asset's stored plan cannot be trusted. The editor does this on save; the command line
    # defaults to the full rebuild.
    [switch]$Incremental,

    # list: show dynamic inputs instead of modules.
    [switch]$DynamicInputs,

    # index: list the modules without probing their inputs. Fast, and enough to answer "what exists";
    # not enough for completion inside a module's argument list.
    [switch]$NoInputs,

    # index: clear the quarantine and try every module again. For after an engine upgrade, when the
    # graph that could not be walked may have been fixed.
    [switch]$Retry,

    # verify: treat an R7 module-version mismatch as an error rather than a warning. For a release
    # gate, where assets built against different modules than the text describes must not ship.
    [switch]$StrictVersions,

    # preview renders one system. visual-diff reads captures without booting Unreal.
    [switch]$Preview,
    [int]$Frames = 30,
    [int]$Warmup,
    [int]$Stride,
    [double]$Step,
    [int]$Width,
    [int]$Height,
    [string]$Center,
    [double]$Distance,
    [double]$Yaw,
    [double]$Pitch,
    [double]$FOV,
    [string]$Background,
    [int]$Seed,
    [switch]$CaptureOnly,
    [switch]$Video,
    [string]$Baseline,
    [string]$Control,
    [string]$ReferenceAsset,
    [string]$Python = 'python',
    [int]$Tiles,
    [int]$Noise,
    [double]$MaxMAE,
    [double]$MaxChanged,
    [double]$MinOverlap,

    # preview / visual-diff: a new output directory.
    # native: a new result .json file.
    # decompile: write the source here instead of printing it.
    [string]$Out,

    # decompile: the Root="..." to stamp on the output. Defaults to Game.
    [string]$Root,

    # coverage / decompile-all / mirror-diff: the content path(s) to scan, several separated by '+'.
    # Defaults to every project mount point.
    [string]$Path,

    # mirror-diff: skip the L2 compile check and report text equivalence only. Much faster, and the
    # right thing when the mirrors were built in the same session that is now diffing them.
    # decompile: print every input, including ones equal to a pristine module's. Diagnostic only --
    # the result is not meant to be maintained, it answers "what did the baseline hide?".
    [switch]$NoDefaults,

    # mirror-diff: skip L2. asset-diff: describe both sides as loaded instead of compiling them
    # first. Diagnostic only -- without the compile the `compiled` fact family reports each side's
    # compile history rather than its content, which is not a comparison of anything.
    [switch]$NoCompile,

    # schema: which stack to probe the module in. Defaults to trying each in turn.
    [string]$Stack,

    # The .uproject. Defaults to the nearest one at or above the target / working directory.
    [string]$Project,

    # Engine root (the directory containing Engine/Binaries). Defaults to the association lookup.
    [string]$Engine,

    # Delete the assets this run created that git reports as untracked. Tracked assets are
    # never touched -- they are reported instead.
    [switch]$CleanNew,

    # asset-diff: write both sides' full fact lists to Saved/DreamFX/*.facts. The console report
    # truncates every fact to 400 characters, which is exactly wrong for chasing a difference that
    # lives past that mark -- and the compiled-fact family routinely does.
    [switch]$DumpFacts,

    # Echo the full commandlet output instead of just the DreamFX lines.
    [switch]$Raw,

    # native: permit the requested write, subject to the operation's own checks.
    # pull: write the values into the source file. Without it pull is a dry run that prints the lines
    # it would change and touches nothing.
    [switch]$Apply,

    # pull: read the values from THIS asset instead of the one the text names. Needed because an
    # export cannot name the asset it came from -- it names the mirror it rebuilds -- so pulling the
    # original's values into that export has no other spelling.
    [string]$Asset,

    # pull: write the structural differences a stack shows, when they can be located without ambiguity.
    # Off by default, and off means report: a module the editor has and the text does not is named, and
    # nothing is written. It adds and removes LINES, where everything else only rewrites characters a
    # literal already occupies.
    [switch]$Structure,

    # pull: ignore the baseline the last -Apply recorded and compare every declared value from scratch.
    # Without one on disk pull already behaves this way, and says so (DFX7114).
    [switch]$NoBaseline
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'dfx-lib.ps1')

# Validate before any early return (including info, corpus and index). An empty supplied
# value must never silently become an ordinary build.
if ($PSBoundParameters.ContainsKey('AllowLossyRebuild')) {
    if ($Command -ne 'build' -or -not $Force -or $All -or $NoSave -or $Incremental -or
        -not $Target -or [IO.Path]::GetExtension($Target) -ne '.dfs' -or
        $AllowLossyRebuild -notmatch '\A[0-9a-fA-F]{40}\z') {
        throw 'Use -AllowLossyRebuild <40-hex LossId> only with build <one.dfs> -Force. Incompatible with -All, -NoSave and -Incremental.'
    }
}

if ($StrictGpu) {
    if ($Command -ne 'build' -or !$Target -or [IO.Path]::GetExtension($Target) -ine '.dfs') {
        throw 'Use -StrictGpu only with build <one.dfs>.'
    }
    foreach ($key in $PSBoundParameters.Keys) {
        if ($key -notin 'Command','Target','Project','Engine','StrictGpu','Force','NoSave','Raw') {
            throw "Unexpected option -$key for build -StrictGpu."
        }
    }
    if (!(Test-Path -LiteralPath $Target -PathType Leaf)) { throw "Expected one existing .dfs file for -StrictGpu." }
}

$nativeMode = $Command -eq 'native'
if ($RenderNative -and !$nativeMode) { throw 'Use -RenderNative only with native.' }
if ($nativeMode) {
    foreach ($key in $PSBoundParameters.Keys) {
        if ($key -notin 'Command','Target','Out','Apply','Project','Engine','Raw','RenderNative') {
            throw "Unexpected option -$key for native."
        }
    }
    if (!$Target -or !$Out -or [IO.Path]::GetExtension($Target) -ine '.json' -or [IO.Path]::GetExtension($Out) -ine '.json') {
        throw 'Use native <request.json> -Out <new-result.json> [-Apply].'
    }
    if (!(Test-Path -LiteralPath $Target -PathType Leaf)) { throw 'Expected a request JSON file.' }
    $requestFile = (Get-Item -LiteralPath $Target -Force).FullName
    $resultFile = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
    if (!(Test-Path -LiteralPath (Split-Path -Parent $resultFile) -PathType Container)) {
        throw 'Choose an existing directory for the native result.'
    }
    if (Test-Path -LiteralPath $resultFile) { throw "Choose a new result file: $resultFile" }
}

if ($Video -and ($CaptureOnly -or !($Preview -or $Command -in 'preview','visual-diff'))) {
    throw '-Video requires preview, visual-diff or build -Preview, without -CaptureOnly.'
}
if ($Preview) {
    if ($Command -ne 'build' -or $All -or !$Target -or [IO.Path]::GetExtension($Target) -ine '.dfs' -or
        $NoSave -or $CleanNew -or $AllowLossyRebuild) {
        throw 'Use -Preview on a single .dfs build that keeps its asset. No loss confirmation is accepted.'
    }
    if ($Out -and (Test-Path -LiteralPath $Out)) { throw "Choose a fresh output directory: $Out" }
}

# ---------------------------------------------------------------- project & engine

function Resolve-Uproject {
    param([string]$Explicit, [string]$StartAt)

    if ($Explicit) {
        if (-not (Test-Path -LiteralPath $Explicit)) { throw "No .uproject at '$Explicit'." }
        return (Resolve-Path -LiteralPath $Explicit).Path
    }

    # Walk up from the target file first, then from the working directory: a source file under
    # DreamSource/FX/ (or the legacy DFX/) sits inside the project, so this finds the right one even when the driver is invoked
    # from somewhere else entirely.
    $roots = @()
    if ($StartAt -and (Test-Path -LiteralPath $StartAt)) {
        $item = Get-Item -LiteralPath $StartAt
        $roots += if ($item.PSIsContainer) { $item.FullName } else { $item.DirectoryName }
    }
    $roots += (Get-Location).Path

    foreach ($root in $roots) {
        $dir = $root
        while ($dir) {
            $found = @(Get-ChildItem -LiteralPath $dir -Filter '*.uproject' -File -ErrorAction SilentlyContinue)
            if ($found.Count -gt 1 -and ($nativeMode -or $StrictGpu)) { throw 'Multiple projects found. Pass -Project.' }
            if ($found.Count -gt 0) { return $found[0].FullName }
            $dir = Split-Path -Parent $dir
        }
    }

    throw "Could not find a .uproject at or above '$($roots -join "', '")'. Pass -Project."
}

function Resolve-EngineRoot {
    param([string]$Explicit, [string]$UprojectPath)

    if ($Explicit) { return (Resolve-Path -LiteralPath $Explicit).Path }
    if ($env:UE_ENGINE_ROOT) { return (Resolve-Path -LiteralPath $env:UE_ENGINE_ROOT).Path }

    $association = (Get-Content -LiteralPath $UprojectPath -Raw -Encoding UTF8 | ConvertFrom-Json).EngineAssociation
    if (-not $association) { throw "The .uproject has no EngineAssociation. Pass -Engine." }

    # A source build registers its root under a GUID association; an installed build uses a
    # version string that lives in a different key.
    $key = 'HKCU:\SOFTWARE\Epic Games\Unreal Engine\Builds'
    if (Test-Path $key) {
        $entry = (Get-ItemProperty -Path $key -ErrorAction SilentlyContinue).$association
        if ($entry) { return (Resolve-Path -LiteralPath $entry).Path }
    }

    $installed = "HKLM:\SOFTWARE\EpicGames\Unreal Engine\$association"
    if (Test-Path $installed) {
        $entry = (Get-ItemProperty -Path $installed -ErrorAction SilentlyContinue).InstalledDirectory
        if ($entry) { return (Resolve-Path -LiteralPath $entry).Path }
    }

    # An engine the launcher installed is not always in the registry; its own manifest still lists it.
    $launcher = Get-DreamFXLauncherEngineRoot -Association $association
    if ($launcher) { return $launcher }

    throw "EngineAssociation '$association' is not registered. Pass -Engine <root> or set UE_ENGINE_ROOT."
}

if ($Command -in 'preview','visual-diff') {
    . (Join-Path $PSScriptRoot 'dfx-visual.ps1')
    $visualExit = Invoke-DreamFXVisual -Options $PSBoundParameters
    exit $visualExit
}

if ($Command -eq 'restore') {
    foreach ($key in $PSBoundParameters.Keys) {
        if ($key -notin 'Command','Target','Project','Apply') { throw "Unexpected option -$key for restore." }
    }
    if (!$Target) { throw 'restore needs a manifest.json.' }
    $uproject = Resolve-Uproject -Explicit $Project -StartAt $Target
    & (Join-Path $PSScriptRoot '../Tools/Recovery/Restore-DreamFXPackage.ps1') -Project $uproject -Manifest $Target -Apply:$Apply
    exit 0
}

# ---------------------------------------------------------------- info
#
# Answered before the engine lookup below, which throws when it finds nothing: info has to work on a
# machine where nothing resolves, because that is often the machine a bug report comes from. Every
# field it cannot determine reads `unknown`. It writes to the output stream (not the host), so it can
# be piped to Set-Clipboard, and it never prints a path.

if ($Command -eq 'info') {
    $pluginRoot = Split-Path -Parent $PSScriptRoot
    $descriptor = Join-Path $pluginRoot 'DreamFX.uplugin'
    $pluginVersion = 'unknown'
    try {
        $versionName = (Get-Content -LiteralPath $descriptor -Raw -Encoding UTF8 | ConvertFrom-Json).VersionName
        if ($versionName) { $pluginVersion = $versionName }
    }
    catch {
        $pluginVersion = 'unknown'
    }

    # Start at the plugin, so an installed copy finds the project it is installed in wherever the
    # command is run from. A standalone checkout with no project above it has no engine to report.
    $engineInfo = [pscustomobject]@{ Version = 'unknown'; Kind = 'unknown' }
    try {
        $infoProject = Resolve-Uproject -Explicit $Project -StartAt $pluginRoot
        $engineInfo = Get-DreamFXEngineInfo -EngineRoot (Resolve-EngineRoot -Explicit $Engine -UprojectPath $infoProject)
    }
    catch {
        # Not found or not registered: both fields stay unknown.
    }

    $edition = if ($PSVersionTable.PSEdition -eq 'Core') { 'pwsh' } else { 'powershell' }
    $locale = try { (Get-UICulture).Name } catch { '' }

    $fields = [ordered]@{
        'plugin.version' = $pluginVersion
        'plugin.commit'  = Get-DreamFXCommit -RepoRoot $pluginRoot
        'engine.version' = $engineInfo.Version
        'engine.kind'    = $engineInfo.Kind
        'os'             = Get-DreamFXOsName
        'locale'         = $locale
        'shell'          = "$edition $($PSVersionTable.PSVersion)"
    }
    Format-DreamFXEnvironment -Fields $fields | Write-Output
    exit 0
}

$uproject = Resolve-Uproject -Explicit $Project -StartAt $Target
$projectRoot = Split-Path -Parent $uproject
$engineRoot = Resolve-EngineRoot -Explicit $Engine -UprojectPath $uproject
$editorCmd = Join-Path $engineRoot 'Engine/Binaries/Win64/UnrealEditor-Cmd.exe'

if (-not (Test-Path -LiteralPath $editorCmd)) {
    throw "UnrealEditor-Cmd.exe not found at '$editorCmd'. Is '$engineRoot' the directory containing Engine/?"
}

Write-Host "dfx: $Command  project=$(Split-Path -Leaf $uproject)  engine=$engineRoot" -ForegroundColor DarkGray

# ---------------------------------------------------------------- corpus
#
# The corpus suites are automation tests, not a commandlet mode, so that the same assertions run from
# the editor's Session Frontend without a second implementation. That means booting the editor instead
# of `-run=`, and reading the verdict out of the log: the automation controller does not set a process
# exit code, so a run whose exit code is 0 tells you nothing on its own.

if ($Command -eq 'corpus') {
    $filter = if ($Target) { $Target } else { 'DreamFX.Corpus' }

    # -stdout and -FullStdOutLogOutput are load-bearing: without them UnrealEditor-Cmd writes only to
    # the log file, this script reads an empty stream, and a run that failed looks exactly like a run
    # that passed. -TestExit is what makes the process leave once the queue drains.
    # Earlier controllers print localized result tokens. Keep this worker's
    # machine-readable lifecycle in English regardless of the desktop language.
    $corpusArguments = @(
        $uproject, '-culture=en',
        "-ExecCmds=Automation RunTests $filter",
        '-TestExit=Automation Test Queue Empty',
        '-unattended', '-nopause', '-nosplash', '-nullrhi', '-NoLiveCoding',
        '-stdout', '-FullStdOutLogOutput'
    )

    $writer = Enter-DreamFXWriter -ProjectFile $uproject
    try {
        $output = & $editorCmd @corpusArguments 2>&1
        $editorExit = $LASTEXITCODE
    } finally { Exit-DreamFXWriter $writer }
    $lines = @($output | ForEach-Object { "$_" })

    # The controller writes Result={Success} / Result={Fail}; the process exit code says nothing about
    # whether any test passed, so these two counts are the verdict. The exit code DOES say whether the
    # process survived: a crash mid-suite leaves the crashed test with no Result line at all, and the
    # counts alone then read "n passed" as if the suite were n tests long. That is how an assert in
    # test 6 of 9 once reported "corpus OK (5 passed)".
    $passed = @($lines | Where-Object { $_.Contains('Result={Success}') }).Count
    $failed = @($lines | Where-Object { $_.Contains('Result={Fail}') }).Count

    if ($editorExit -ne 0 -and $failed -eq 0) {
        foreach ($line in ($lines | Select-Object -Last 40)) {
            Write-Host ($line -replace '^\[[^\]]*\]\[\s*\d+\]', '') -ForegroundColor DarkGray
        }
        Write-Host ''
        Write-Host "dfx: corpus CRASHED (editor exit $editorExit after $passed passed); the log tail above is the crash site" -ForegroundColor Red
        exit 1
    }

    foreach ($line in $lines) {
        if ($Raw) { Write-Host $line; continue }
        if ($line -match 'Result=\{Fail\}|LogAutomationController: Error:') {
            Write-Host ($line -replace '^\[[^\]]*\]\[\s*\d+\]', '') -ForegroundColor Red
        }
    }

    Write-Host ''
    if ($passed + $failed -eq 0) {
        Write-Host "dfx: corpus ran no tests for filter '$filter'. Is DreamFXEditor built and enabled?" -ForegroundColor Red
        exit 1
    }
    if ($failed -gt 0) {
        Write-Host "dfx: corpus FAILED ($failed failed, $passed passed)" -ForegroundColor Red
        exit $failed
    }
    Assert-DreamFXAutomationRun -Lines $lines
    Write-Host "dfx: corpus OK ($passed passed)" -ForegroundColor Green
    exit 0
}

# ---------------------------------------------------------------- index
#
# The index walks every module in the library and probes its inputs, and some module graphs make the
# engine's own traversal recurse without bound -- `/Niagara/Modules/Masks/ConeMask` on stock UE 5.8
# is one, and `dfx schema` on it has always died the same way. A stack overflow is not something a
# plugin can catch, so the commandlet records the module it is about to probe and quarantines
# whatever was still in flight when the next run starts. This loop is the other half: it re-runs
# until the walk completes, so a handful of bad graphs costs a few extra boots rather than the
# feature.

if ($Command -eq 'index') {
    $indexArguments = @($uproject, '-run=DreamFX', '-Index')
    if ($Out) { $indexArguments += "-Out=$Out" }
    if ($NoInputs) { $indexArguments += '-NoInputs' }
    if ($Retry) { $indexArguments += '-Retry' }
    $indexArguments += @('-unattended', '-nopause', '-nosplash', '-nullrhi')

    $maxAttempts = 12
    for ($attempt = 1; $attempt -le $maxAttempts; $attempt++) {
        # -Retry clears the quarantine, so it must apply to the FIRST attempt only; a retry on every
        # attempt would clear the very record that lets the loop make progress.
        if ($attempt -gt 1) { $indexArguments = @($indexArguments | Where-Object { $_ -ne '-Retry' }) }

        $indexOutput = & $editorCmd @indexArguments 2>&1
        $indexExit = $LASTEXITCODE

        foreach ($line in $indexOutput) {
            $text = "$line"
            if ($text -notmatch 'LogDreamFX') { continue }
            $stripped = ($text -replace '^\[[^\]]*\]\[\s*\d+\]', '') -replace '^LogInit: Display: ', ''
            $colour = if ($stripped -match ': Error:') { 'Red' } elseif ($stripped -match ': Warning:') { 'Yellow' } else { 'Gray' }
            Write-Host $stripped -ForegroundColor $colour
        }

        if ($indexExit -eq 0) {
            Write-Host ''
            Write-Host "dfx: index OK (attempt $attempt of at most $maxAttempts)" -ForegroundColor Green
            exit 0
        }

        Write-Host "dfx: index run $attempt ended at exit $indexExit; re-running to quarantine the module that stopped it" -ForegroundColor DarkYellow
    }

    Write-Host ''
    Write-Host "dfx: index FAILED -- still not complete after $maxAttempts attempts." -ForegroundColor Red
    Write-Host '     Each attempt quarantines one module, so this many failures means something else is wrong.' -ForegroundColor DarkGray
    exit 1
}

# ---------------------------------------------------------------- argument assembly

# An obsolete DLL cannot claim the reviewed build route. Never retry on its legacy -Force path.
$buildMode = $Command -eq 'build'
$entry = if ($nativeMode) { 'DreamFXNative' }
         elseif ($StrictGpu) { 'DreamFXStrictGpuBuild' }
         elseif ($buildMode) { 'DreamFXSafeBuild' }
         else { 'DreamFX' }
$arguments = @($uproject, "-run=$entry")

# Read by FGraphSurgeon::Create, not by the commandlet, so it is not part of any one command.
if ($ForceReflectionBackend) { $arguments += '-DreamFXForceReflectionBackend' }

switch ($Command) {
    'native' {
        # Unreal may find switches inside quoted paths. Only the explicit driver
        # switch may grant write access. Reject alternate streams as well.
        foreach ($file in $requestFile, $resultFile, $uproject) {
            if (![IO.Path]::IsPathFullyQualified($file) -or $file -match '\s[-/]NativeApply(?:\s|$)' -or
                $file.Substring([IO.Path]::GetPathRoot($file).Length) -match '[:\x00-\x1f]') {
                throw "Ambiguous native path: $file"
            }
        }
        $arguments += @("-RequestFile=$requestFile", "-ResultFile=$resultFile")
        if ($Apply) { $arguments += '-NativeApply' }
    }
    'build' {
        if (-not $All) {
            if (-not $Target) { throw "build needs a source file, or -All." }
            $arguments += "-File=$((Resolve-Path -LiteralPath $Target).Path)"
        }
        if ($Force) { $arguments += '-Force' }
        if ($StrictGpu) { $arguments += '-StrictGpu' }
        if ($Preview) { $arguments += '-ReportPreviewTarget' }
        if ($AllowLossyRebuild) { $arguments += "-AllowLossyRebuild=$AllowLossyRebuild" }
        if ($NoSave) { $arguments += '-NoSave' }
        if ($NoWriteScope) { $arguments += '-NoWriteScope' }
        if ($RebuildOnStructural) { $arguments += '-RebuildOnStructural' }
        if ($RebuildOnSwitch) { $arguments += '-RebuildOnSwitch' }
        if ($RebuildPerAdd) { $arguments += '-RebuildPerAdd' }
        if ($ClearPerModule) { $arguments += '-ClearPerModule' }
        if ($Incremental) { $arguments += '-Incremental' }
        if ($Window -gt 0) { $arguments += "-Window=$Window" }
    }
    'verify' {
        if (-not $All) {
            if (-not $Target) { throw "verify needs a source file, or -All." }
            $arguments += "-File=$((Resolve-Path -LiteralPath $Target).Path)"
        }
        $arguments += '-Verify'
        if ($StrictVersions) { $arguments += '-StrictVersions' }
    }
    'lint' {
        if (-not $All) {
            if (-not $Target) { throw "lint needs a source file, or -All." }
            $arguments += "-File=$((Resolve-Path -LiteralPath $Target).Path)"
        }
        $arguments += '-Lint'
    }
    'decompile' {
        if (-not $Target) { throw "decompile needs an asset path, e.g. /Game/FX/NS_Spark." }
        $arguments += "-Decompile=$Target"
        if ($Out) { $arguments += "-Out=$Out" }
        if ($Root) { $arguments += "-Root=$Root" }
        if ($NoDefaults) { $arguments += '-NoDefaults' }
    }
    'decompile-all' {
        $arguments += '-DecompileAll'
        if ($Path) { $arguments += "-Path=$Path" }
    }
    'mirror-diff' {
        $arguments += '-MirrorDiff'
        if ($Path) { $arguments += "-Path=$Path" }
        if ($NoCompile) { $arguments += '-NoCompile' }
    }
    'asset-diff' {
        $arguments += '-AssetDiff'
        if ($Path) { $arguments += "-Path=$Path" }
        if ($DumpFacts) { $arguments += '-DreamFXDumpFacts' }
        if ($NoCompile) { $arguments += '-NoCompile' }
    }
    'coverage' {
        $arguments += '-Coverage'
        if ($Path) { $arguments += "-Path=$Path" }
    }
    'rename' {
        if (-not $Target) { throw "rename needs <asset>:<oldName>:<newName>, e.g. /Game/FX/NS_Spark:Sparks:Embers" }
        $arguments += "-Rename=$Target"
    }
    'graph' {
        $arguments += '-Graph'
    }
    'schema' {
        if (-not $Target) { throw "schema needs a module name." }
        $arguments += "-Schema=$Target"
        if ($Stack) { $arguments += "-Stack=$Stack" }
    }
    'list' {
        $arguments += if ($DynamicInputs) { '-ListDynamicInputs' } else { '-ListModules' }
    }
    'pull' {
        if (-not $Target) { throw "pull needs a source file, e.g. DreamSource/FX/Decompiled/Game/FX/NS_Spark.dfs" }
        $arguments += "-Pull=$((Resolve-Path -LiteralPath $Target).Path)"
        if ($Asset) { $arguments += "-Asset=$Asset" }
        if ($Apply) { $arguments += '-Apply' }
        if ($Structure) { $arguments += '-Structure' }
        if ($NoBaseline) { $arguments += '-NoBaseline' }
    }
}

$arguments += @('-unattended', '-nopause', '-nosplash')
if ($StrictGpu -or $RenderNative) {
    $arguments += @('-AllowCommandletRendering', '-RenderOffscreen', '-d3d12')
} else {
    $arguments += '-nullrhi'
}

# ---------------------------------------------------------------- snapshot for -CleanNew

function Get-AssetSnapshot {
    param([string]$Root, [switch]$RequireComplete)
    $map = @{}
    # An incomplete snapshot cannot establish which assets are safe to remove, so -CleanNew fails
    # closed. Without it the snapshot only feeds the "assets written" report, and one unreadable
    # directory under Plugins/ must not fail every build.
    $scanErrors = if ($RequireComplete) { 'Stop' } else { 'SilentlyContinue' }
    foreach ($dir in @((Join-Path $Root 'Content'), (Join-Path $Root 'Plugins'))) {
        if (-not (Test-Path -LiteralPath $dir)) { continue }
        foreach ($file in Get-ChildItem -LiteralPath $dir -Filter '*.uasset' -File -Recurse -ErrorAction $scanErrors) {
            $map[$file.FullName] = $file.LastWriteTimeUtc
        }
    }
    return $map
}

$writer = $null
if ($nativeMode -or $CleanNew -or $Command -in 'build','decompile','decompile-all','mirror-diff','rename','asset-diff' -or
    ($Command -eq 'pull' -and $Apply)) {
    $writer = Enter-DreamFXWriter -ProjectFile $uproject
}
try {
$trackAssets = $CleanNew -or $Command -eq 'build'
$before = if ($trackAssets) { Get-AssetSnapshot -Root $projectRoot -RequireComplete:$CleanNew } else { @{} }

# ---------------------------------------------------------------- run

# A unique log ties the completion verdict to this process. An old project log must
# never turn a startup failure into a successful build.
$engineLog = Join-Path $projectRoot ('Saved/Logs/DreamFX-' + [guid]::NewGuid().ToString('N') + '.log')
$arguments += "-abslog=$engineLog"
$output = & $editorCmd @arguments 2>&1
$exit = $LASTEXITCODE

# Honor this run's DreamFX result, retaining process failures except the documented
# exit-3 anomaly after a clean shutdown. Keep the unique log for diagnosis.
if (Test-Path -LiteralPath $engineLog) {
    $lines = @(Get-Content -LiteralPath $engineLog -Encoding utf8)
    $resolvedExit = Get-DreamFXExitCode -ProcessExit $exit -LogLines $lines -Entry $entry
    if (($buildMode -or $nativeMode) -and !($lines -match ("Commandlet " + $entry + 'Commandlet_\d+ finished execution'))) {
        Write-Warning "$entry did not finish. Check $engineLog and rebuild the DreamFX editor module if it predates this driver."
    }
    if ($resolvedExit -ne $exit) {
        Write-Host "dfx: process exit $exit, DreamFX result $resolvedExit from $engineLog" -ForegroundColor DarkYellow
    }
    $exit = $resolvedExit
} elseif ($buildMode) {
    throw "Cannot verify safe build completion. No log at $engineLog."
} elseif ($nativeMode) {
    Write-Warning "Cannot verify native completion. No log at $engineLog."
    if ($exit -eq 0) { $exit = 1 }
}

# Each run has its own log; keep the recent ones for diagnosis instead of letting them pile up.
Get-ChildItem -LiteralPath (Split-Path -Parent $engineLog) -Filter 'DreamFX-*.log' -File -ErrorAction SilentlyContinue |
    Sort-Object LastWriteTimeUtc -Descending | Select-Object -Skip 20 |
    Remove-Item -Force -ErrorAction SilentlyContinue

if ($Raw) {
    $output | ForEach-Object { $_ }
}
else {
    # Output is grouped into records before anything is filtered, because a UE_LOG of a multi-line
    # message writes the category prefix on the FIRST line only. Filtering line by line therefore
    # kept the first line of a diagnostic and threw away every line after it -- so DFX6006, whose
    # whole value is the translator's own error text, arrived ending in a bare colon and saying
    # nothing. That cost an afternoon of looking for the missing message in the compiler.
    #
    # A record starts at a line that opens with a log category, optionally behind the engine's
    # [timestamp][frame] stamp. Anything else continues the record above it.
    $records = @()
    $current = $null
    foreach ($line in $output) {
        $text = "$line"
        if ($text -match '^(\[[^\]]*\]\[\s*\d+\])?[A-Za-z_][A-Za-z0-9_]*:\s') {
            if ($null -ne $current) { $records += , $current }
            $current = @($text)
        }
        elseif ($null -ne $current) {
            $current += $text
        }
        # A continuation before any record has started belongs to nothing and is dropped, which is
        # what happens to the engine's pre-log banner.
    }
    if ($null -ne $current) { $records += , $current }

    # Every DreamFX record is emitted twice: once raw and once re-wrapped through LogInit, always
    # adjacent. Collapsing only *consecutive* duplicates is what makes this safe -- a global
    # seen-set also eats lines that legitimately repeat, such as the same module appearing in the
    # dependency listing of two different source files.
    $previous = $null
    foreach ($record in $records) {
        if ($record[0] -notmatch 'LogDreamFX') { continue }

        $stripped = @($record | ForEach-Object { $_ -replace '^\[[^\]]*\]\[\s*\d+\]', '' })
        $stripped[0] = $stripped[0] -replace '^LogInit: Display: ', ''

        $joined = $stripped -join "`n"
        if ($joined -eq $previous) { continue }
        $previous = $joined

        $colour = if ($stripped[0] -match ': Error:| error DFX') { 'Red' }
                  elseif ($stripped[0] -match ': Warning:| warning DFX') { 'Yellow' }
                  else { 'Gray' }
        foreach ($outputLine in $stripped) {
            Write-Host $outputLine -ForegroundColor $colour
        }
    }
}

if ($StrictGpu -and $exit -eq 0) { Assert-DreamFXStrictGpuResult -LogLines $lines }

if ($nativeMode) {
    $accepted = Test-DreamFXNativeResult -Path $resultFile
    if (!$accepted -and $exit -eq 0) { $exit = 1 }
}

# ---------------------------------------------------------------- asset report

if ($trackAssets) {
    $after = Get-AssetSnapshot -Root $projectRoot -RequireComplete:$CleanNew
    $touched = @(Get-DreamFXAssetChanges -Before $before -After $after)

    if ($touched.Count -gt 0) {
        Write-Host ''
        Write-Host 'Assets written to disk by this run:' -ForegroundColor DarkGray

        foreach ($change in $touched) {
            $path = $change.Path
            $relative = [System.IO.Path]::GetRelativePath($projectRoot, $path) -replace '\\', '/'

            # Git-untracked is not the same as created by this run. The snapshot
            # decides whether cleanup is allowed; Git additionally protects tracked assets.
            $ageLabel = if ($change.Existed) { 'EXISTING' } else { 'NEW' }

            # Query from the asset's own directory, not the project root: plugins are frequently
            # their own repositories, and asking the project root about a plugin file returns
            # "fatal: not a git repository" -- which reads identically to "tracked and unchanged"
            # and would make -CleanNew skip exactly the files it exists to remove.
            $assetDir = Split-Path -Parent $path
            $repoRoot = & git -C $assetDir rev-parse --show-toplevel 2>&1
            $repoExit = $LASTEXITCODE

            if ($repoExit -ne 0) {
                # Only the expected non-repository failure permits cleanup. Unknown
                # git errors (permissions, unsafe ownership, etc.) must fail closed.
                if (($repoRoot -join "`n") -notmatch 'not a git repository') {
                    Write-Warning "Cannot determine version-control status of '$relative'; preserved. $repoRoot"
                    continue
                }
                Write-Host "  $relative  [written, not under version control]" -ForegroundColor Green
                if ($CleanNew -and -not $change.Existed) {
                    Remove-Item -LiteralPath $path -Force
                    Write-Host '    deleted (-CleanNew)' -ForegroundColor DarkGray
                }
                continue
            }

            # --ignored=matching reports individual ignored files rather than collapsing them into
            # their ignored parent directory.
            $status = & git -C $assetDir status --porcelain --untracked-files=all --ignored=matching -- $path 2>&1
            if ($LASTEXITCODE -ne 0) {
                Write-Warning "Cannot determine version-control status of '$relative'; preserved. $status"
                continue
            }

            $ignored = $false
            if (-not $status) {
                & git -C $assetDir check-ignore -q -- $path
                if ($LASTEXITCODE -gt 1) {
                    Write-Warning "Cannot determine ignore status of '$relative'; preserved."
                    continue
                }
                $ignored = $LASTEXITCODE -eq 0
            }

            if ($status -match '^\?\?' -or $status -match '^!!' -or $ignored) {
                $label = if ($ignored -or $status -match '^!!') { "$ageLabel (gitignored)" } else { "$ageLabel (untracked)" }
                Write-Host "  $relative  [$label]" -ForegroundColor Green
                if ($CleanNew -and -not $change.Existed) {
                    Remove-Item -LiteralPath $path -Force
                    Write-Host '    deleted (-CleanNew)' -ForegroundColor DarkGray
                }
            }
            elseif ($status) {
                # git already knows this file, so the run overwrote content someone may want to
                # keep -- that is the author's call, not ours.
                Write-Host "  $relative  [TRACKED AND MODIFIED]" -ForegroundColor Red
                Write-Host "    restore with: git -C `"$repoRoot`" checkout -- `"$path`"" -ForegroundColor DarkGray
            }
            else {
                Write-Host "  $relative  [rewritten, byte-identical]" -ForegroundColor DarkGray
            }
        }
    }
}

} finally { Exit-DreamFXWriter $writer }

if ($exit -eq 0 -and $Preview) {
    $outputs = @($lines | Select-String -Pattern 'LogDreamFX: Display: DFXPreviewAsset=(/\S+)\s*$' |
        ForEach-Object { $_.Matches[0].Groups[1].Value } | Select-Object -Unique)
    if ($outputs.Count -ne 1) { throw "Build did not identify exactly one saved system. See $engineLog" }
    . (Join-Path $PSScriptRoot 'dfx-visual.ps1')
    $project = $uproject
    $Command = 'preview'
    $Target = $outputs[0]
    $options = @{}
    foreach ($key in $PSBoundParameters.Keys) {
        if ($key -in 'Tiles','Noise','MaxMAE','MaxChanged','MinOverlap','Frames','Warmup','Stride','Step',
                     'Width','Height','Center','Distance','Yaw','Pitch','FOV','Background','Seed') {
            $options[$key] = $PSBoundParameters[$key]
        }
    }
    $exit = Invoke-DreamFXVisual -Options $options
}

Write-Host ''
if ($exit -eq 0) {
    Write-Host "dfx: OK (exit 0)" -ForegroundColor Green
}
else {
    Write-Host "dfx: FAILED (exit $exit)" -ForegroundColor Red
}
exit $exit
