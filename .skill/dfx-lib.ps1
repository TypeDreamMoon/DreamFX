$ErrorActionPreference = 'Stop'
# Shared driver decisions. The caller owns process launch and file deletion.
function Get-DreamFXExitCode {
    param(
        [int]$ProcessExit, [string[]]$LogLines, [switch]$RequireSafeBuild,
        [ValidateSet('DreamFX', 'DreamFXSafeBuild', 'DreamFXStrictGpuBuild', 'DreamFXNative')] [string]$Entry = 'DreamFX'
    )

    if ($RequireSafeBuild) { $Entry = 'DreamFXSafeBuild' }
    $commandlet = $Entry + 'Commandlet'
    $reported = @($LogLines | Select-String -Pattern ("Commandlet " + $commandlet + '_\d+ finished execution \(result (-?\d+)\)'))
    if ($reported.Count -eq 0) {
        if ($Entry -ne 'DreamFX' -and $ProcessExit -eq 0) { return 1 }
        return $ProcessExit
    }
    $result = [int]$reported[-1].Matches[0].Groups[1].Value
    if ($result -ne 0 -or $ProcessExit -eq 0) { return $result }

    # The known exit-3 anomaly is only accepted after a clean shutdown. Crashes after
    # commandlet completion must still fail, even when the commandlet itself returned zero.
    $cleanShutdown = @($LogLines | Where-Object { $_ -match 'LogExit: Exiting\.' }).Count -gt 0
    $fatal = @($LogLines | Where-Object { $_ -match 'Fatal error:|Unhandled Exception:|Assertion failed:' }).Count -gt 0
    if ($ProcessExit -eq 3 -and $cleanShutdown -and -not $fatal) { return 0 }
    return $ProcessExit
}

# Two descriptors under the same directory share Content. Resolve junctions
# before comparing, but allow independent hosts with the same descriptor name.
function Get-DreamFXProjectDirectory {
    param([string]$ProjectFile)

    $file = Get-Item -LiteralPath $ProjectFile -Force
    if ($file -isnot [IO.FileInfo] -or $file.Extension -ine '.uproject' -or
        ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw 'Expected a regular .uproject descriptor.'
    }

    $dir = $file.Directory
    $suffix = ''
    $links = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    while ($dir.Parent) {
        if ($dir.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            if (!$links.Add($dir.FullName)) { throw 'Loop in project directory links.' }
            $dir = $dir.ResolveLinkTarget($true)
            if (!$dir) { throw 'Could not resolve project directory link.' }
        } else {
            $suffix = [IO.Path]::Combine($dir.Name, $suffix)
            $dir = $dir.Parent
        }
    }
    return [IO.Path]::Combine($dir.FullName, $suffix)
}

# Fail closed if a running Unreal process does not identify its project.
function Assert-DreamFXOffline {
    param([string]$ProjectFile)

    if (!$IsWindows) { throw 'Checking active Unreal projects requires Windows.' }
    $projectPath = Get-DreamFXProjectDirectory $ProjectFile
    foreach ($proc in Get-CimInstance Win32_Process -Filter "Name LIKE 'UnrealEditor%.exe'" -ErrorAction Stop) {
        $projects = [regex]::Matches([string]$proc.CommandLine,
            '(?i)(?:^|\s)(?:-Project=)?(?:"(?:-Project=)?([^"]+\.uproject)"|([^\s"]+\.uproject))(?=\s|$)')
        $other = if ($projects.Count -eq 1) { $projects[0].Groups[1].Value + $projects[0].Groups[2].Value }
        if (!$other -or ![IO.Path]::IsPathFullyQualified($other) -or
            !(Test-Path -LiteralPath $other -PathType Leaf) -or
            (Get-DreamFXProjectDirectory $other) -eq $projectPath) {
            throw 'Close this project and stop its Unreal commandlets first. An active Unreal process uses this project or could not be identified.'
        }
    }
}

# The process inventory alone has a race before the second Unreal process starts.
# Hold this session-local object through reporting and any first-build cleanup.
function Enter-DreamFXWriter {
    param([Parameter(Mandatory)][string]$ProjectFile)
    if (!$IsWindows) { throw 'Offline DreamFX writes require the Windows host.' }
    $path = (Get-DreamFXProjectDirectory $ProjectFile).ToUpperInvariant()
    $id = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($path)))
    $created = $false
    $guard = [Threading.Mutex]::new($true, "Local\DreamFX.Writer.$id", [ref]$created)
    if (!$created) {
        $guard.Dispose()
        throw 'An offline DreamFX operation already owns this project. Wait for it to finish.'
    }
    try {
        Assert-DreamFXOffline -ProjectFile $ProjectFile
        return $guard
    } catch {
        $guard.ReleaseMutex()
        $guard.Dispose()
        throw
    }
}

function Exit-DreamFXWriter {
    param([Threading.Mutex]$Guard)
    if ($Guard) {
        try { $Guard.ReleaseMutex() } finally { $Guard.Dispose() }
    }
}

function Assert-DreamFXStrictGpuResult {
    param([string[]]$LogLines)

    # Binding refresh can trigger a second compile. Only the final report counts.
    $reports = @($LogLines | Select-String -Pattern 'LogDreamFX: Display: DreamFXValidation (.*)$')
    if (!$reports.Count) { throw 'Missing DreamFXValidation in the strict GPU build log.' }
    $report = $reports[-1].Matches[0].Groups[1].Value | ConvertFrom-Json -AsHashtable -NoEnumerate
    if ($report -isnot [Collections.IDictionary] -or $report.strictGpu -isnot [bool] -or !$report.strictGpu -or
        $report.succeeded -isnot [bool] -or !$report.succeeded -or
        $report.rhi -isnot [string] -or $report.rhi -cne 'D3D12' -or
        $report.shaderMap -isnot [string] -or $report.shaderMap -cne 'Passed') {
        throw 'Strict GPU validation did not confirm a passing D3D12 ShaderMap.'
    }
}

# Accept one complete invocation only. UE can exit successfully on a failed or incomplete run.
function Assert-DreamFXAutomationRun {
    param([Parameter(Mandatory)][AllowEmptyString()][string[]]$Lines)
    $found = -1
    $drains = 0
    $planned = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    $started = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    $passed = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($line in $Lines) {
        if ($line -notmatch 'LogAutomation(CommandLine|Controller):\s*(?:(Display|Warning|Error|Log):\s*)?(.+?)\s*$') { continue }
        $category, $severity, $message = $Matches[1], $Matches[2], $Matches[3]
        if ($severity -eq 'Error') { throw "Automation error: $message" }
        if ($category -eq 'CommandLine') {
            if ($message -match '^Found (\d+) automation tests based on .+') {
                if ($found -ne -1) { throw 'Unexpected second discovery list.' }
                $found = [int]$Matches[1]
            } elseif ($message -match 'Automation Test Queue Empty (\d+) tests performed') {
                if (++$drains -ne 1 -or [int]$Matches[1] -ne $found -or $passed.Count -ne $found) {
                    throw 'Unexpected queue drain or missing results.'
                }
            } elseif ($found -gt $planned.Count -and !$started.Count) {
                if (!$planned.Add($message.Trim())) { throw "Duplicate test path: $message" }
            }
        } elseif ($message -match '^Test Started\. Name=\{.*\} Path=\{(.+)\}$') {
            $path = $Matches[1]
            if (!$planned.Contains($path) -or !$started.Add($path) -or $drains) { throw "Unexpected test start: $path" }
        } elseif ($message -match '^Test Completed\. Result=\{(\w+)\} Name=\{.*\} Path=\{(.+)\}$') {
            $state, $path = $Matches[1], $Matches[2]
            if ($state -ne 'Success' -or !$started.Contains($path) -or !$passed.Add($path) -or $drains) {
                throw "Unexpected test result for $path ($state)."
            }
        } elseif ($message -match '\b(?:skipped|skipping)\b|^\s*(?:\[skip\]|skip:)') {
            throw "Automation reported a skip: $message"
        }
    }
    if ($found -lt 1 -or $drains -ne 1 -or $planned.Count -ne $found -or $passed.Count -ne $found) {
        throw "Incomplete automation run: $found discovered, $($started.Count) started, $($passed.Count) succeeded, $drains queue completions."
    }
}

function Test-DreamFXNativeResult {
    param([string]$Path)

    # Keep the original envelope available even after a commandlet failure.
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) {
        Write-Warning "Missing native result: $Path"
        return $false
    }
    Write-Host "Native result: $Path"
    $document = $null
    try {
        $document = [Text.Json.JsonDocument]::Parse([string](Get-Content -LiteralPath $Path -Raw -Encoding utf8))
        $reply = $document.RootElement
        if ($reply.ValueKind -ne 'Object' -or @($reply.EnumerateObject() | Where-Object Name -eq 'ok').Count -ne 1) {
            throw 'Expected a single ok flag.'
        }
        if ($reply.GetProperty('ok').ValueKind -eq 'False') {
            Write-Warning "Native request failed: $($reply.GetProperty('error').GetString())"
            return $false
        }
        if ($reply.GetProperty('ok').ValueKind -ne 'True' -or $reply.GetProperty('result').ValueKind -ne 'Object') {
            throw 'Expected boolean ok and a result object.'
        }
        return $true
    } catch {
        Write-Warning "Invalid native result at $Path. $($_.Exception.Message)"
        return $false
    } finally {
        if ($document) { $document.Dispose() }
    }
}

function Get-DreamFXAssetChanges {
    param([hashtable]$Before, [hashtable]$After)

    foreach ($path in ($After.Keys | Sort-Object)) {
        $existed = $Before.ContainsKey($path)
        if (-not $existed -or $Before[$path] -ne $After[$path]) {
            [pscustomobject]@{ Path = $path; Existed = $existed }
        }
    }
}

function Get-DreamFXLauncherEngineRoot {
    # The Epic Games Launcher records every engine it installs in LauncherInstalled.dat, but writes
    # the HKLM "Unreal Engine\<version>" key only on some installs: an engine moved to another drive,
    # or installed by a newer launcher, has the manifest entry and no key, so a project with
    # EngineAssociation "5.8" resolves nowhere in the registry. The engine itself is the entry whose
    # AppName is exactly UE_<association>; the same InstallLocation also appears under plugin
    # artifacts (FabPlugin_5.8, QuixelBridge_5.8), which is why the name is matched whole.
    param(
        [string]$Association,
        [string]$ManifestPath = (Join-Path $env:ProgramData 'Epic/UnrealEngineLauncher/LauncherInstalled.dat')
    )

    if (-not $Association -or -not $ManifestPath -or -not (Test-Path -LiteralPath $ManifestPath)) { return $null }
    try {
        $manifest = Get-Content -LiteralPath $ManifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
    }
    catch {
        return $null
    }

    foreach ($entry in @($manifest.InstallationList)) {
        if ($entry.AppName -ceq "UE_$Association" -and $entry.InstallLocation -and (Test-Path -LiteralPath $entry.InstallLocation)) {
            return (Resolve-Path -LiteralPath $entry.InstallLocation).Path
        }
    }
    return $null
}

# ---------------------------------------------------------------- info
#
# `dfx.ps1 info` prints what a bug report needs. Everything is read from files and git; nothing is
# launched, and no absolute path is ever returned, because the output is meant to be pasted into a
# public issue.

function Get-DreamFXEngineInfo {
    # Version from Engine/Build/Build.version; kind from InstalledBuild.txt, which only installed
    # (launcher) engines ship. A tree with engine sources and no such file is a source build.
    param([string]$EngineRoot)

    $version = 'unknown'
    $kind = 'unknown'
    if ($EngineRoot -and (Test-Path -LiteralPath $EngineRoot)) {
        $buildVersion = Join-Path $EngineRoot 'Engine/Build/Build.version'
        if (Test-Path -LiteralPath $buildVersion) {
            try {
                $build = Get-Content -LiteralPath $buildVersion -Raw -Encoding UTF8 | ConvertFrom-Json
                if ($null -ne $build.MajorVersion -and $null -ne $build.MinorVersion) {
                    $version = '{0}.{1}.{2}' -f [int]$build.MajorVersion, [int]$build.MinorVersion, [int]$build.PatchVersion
                }
            }
            catch {
                $version = 'unknown'
            }
        }
        if (Test-Path -LiteralPath (Join-Path $EngineRoot 'Engine/Build/InstalledBuild.txt')) { $kind = 'launcher' }
        elseif (Test-Path -LiteralPath (Join-Path $EngineRoot 'Engine/Source/Runtime')) { $kind = 'source' }
    }
    [pscustomobject]@{ Version = $version; Kind = $kind }
}

function Get-DreamFXCommit {
    # "<short hash> (<branch>)[ dirty]" for the repository whose top level is $RepoRoot, else unknown.
    # A plugin unpacked from a zip into a project that is itself a repository sits below that
    # repository's top level; reporting the project's commit there would be wrong, so it is unknown.
    param([string]$RepoRoot)

    if (-not $RepoRoot -or -not (Get-Command git -ErrorAction SilentlyContinue)) { return 'unknown' }
    try {
        $prefix = & git -C $RepoRoot rev-parse --show-prefix 2>$null
        if ($LASTEXITCODE -ne 0 -or $prefix) { return 'unknown' }
        $hash = & git -C $RepoRoot rev-parse --short HEAD 2>$null
        if ($LASTEXITCODE -ne 0 -or -not $hash) { return 'unknown' }
        $branch = & git -C $RepoRoot rev-parse --abbrev-ref HEAD 2>$null
        if ($LASTEXITCODE -ne 0 -or -not $branch) { $branch = 'unknown' }
        elseif ($branch -eq 'HEAD') { $branch = 'detached' }
        $dirty = & git -C $RepoRoot status --porcelain --untracked-files=no 2>$null
        $suffix = if ($LASTEXITCODE -eq 0 -and $dirty) { ' dirty' } else { '' }
        return "$hash ($branch)$suffix"
    }
    catch {
        return 'unknown'
    }
}

function Get-DreamFXOsName {
    try {
        if ($IsWindows -or $env:OS -eq 'Windows_NT') {
            $current = Get-ItemProperty -Path 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion' -ErrorAction Stop
            $build = [int]$current.CurrentBuild
            # ProductName still says "Windows 10" on Windows 11; the build number is what tells them apart.
            $name = if ($build -ge 22000) { 'Windows 11' } else { 'Windows 10' }
            $text = "$name $($current.EditionID) 10.0.$build"
            if ($null -ne $current.UBR) { $text += ".$($current.UBR)" }
            if ($current.DisplayVersion) { $text += " ($($current.DisplayVersion))" }
            return $text
        }
        $description = [System.Runtime.InteropServices.RuntimeInformation]::OSDescription
        if ($description) { return $description.Trim() }
    }
    catch {
    }
    return 'unknown'
}

function Format-DreamFXEnvironment {
    # One "key : value" line per field, keys padded to one column, in the order given.
    param([System.Collections.Specialized.OrderedDictionary]$Fields, [string]$Title = 'DreamFX environment')

    $width = ($Fields.Keys | ForEach-Object { $_.Length } | Measure-Object -Maximum).Maximum
    $lines = @($Title)
    foreach ($key in $Fields.Keys) {
        $value = if ([string]::IsNullOrWhiteSpace([string]$Fields[$key])) { 'unknown' } else { [string]$Fields[$key] }
        $lines += ('{0} : {1}' -f $key.PadRight($width), $value)
    }
    return $lines
}