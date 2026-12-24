#Requires -Version 7.0
<#
.SYNOPSIS
    Inspect an approved lossy rebuild, or restore its original package with -Apply.
.DESCRIPTION
    Offline only. Both snapshots must be complete. Every byte in the current
    package must still match the saved result. Never overwrite later edits.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Project,
    [Parameter(Mandatory)][string]$Manifest,
    [switch]$Apply
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$projectFile = Get-Item -LiteralPath $Project
if ($projectFile.PSIsContainer -or $projectFile.Extension -ine '.uproject') { throw 'Expected a .uproject file.' }
$root = $projectFile.DirectoryName
$extensions = '.uasset', '.uexp', '.ubulk', '.uptnl', '.m.ubulk', '.upayload'
$folder = (Get-Item -LiteralPath $Manifest).DirectoryName

function Assert-LocalFile {
    param([string]$File)
    $dir = [IO.Path]::GetFullPath($File)
    if (-not $dir.StartsWith(($root + [IO.Path]::DirectorySeparatorChar), [StringComparison]::OrdinalIgnoreCase)) {
        throw "File is outside this project: $File"
    }
    while ($dir -ine $root) {
        if ([IO.File]::GetAttributes($dir) -band [IO.FileAttributes]::ReparsePoint) {
            throw "Linked paths are not supported for package recovery: $dir"
        }
        $dir = [IO.Path]::GetDirectoryName($dir)
    }
}

function Read-Snapshot {
    param([string]$Name)
    $file = Join-Path $folder $Name
    Assert-LocalFile $file
    $doc = Get-Content -LiteralPath $file -Raw -Encoding utf8 | ConvertFrom-Json -AsHashtable
    if ($doc.version -ne 1 -or $doc.lossId -notmatch '^[0-9a-f]{40}$' -or
        $doc.assetPath -notmatch '^/[\p{L}\p{M}\p{N}_-]+(/[\p{L}\p{M}\p{N}_-]+)+$' -or
        -not [IO.Path]::IsPathFullyQualified($doc.packageFile)) {
        throw "Invalid backup record: $file"
    }
    return $doc
}

function Get-PackageParts {
    param([object[]]$Records)
    $parts = @{}
    foreach ($record in $Records) {
        $ext = $record.extension
        if ($extensions -cnotcontains $ext -or $parts.ContainsKey($ext) -or
            $record.sha1 -notmatch '^[0-9a-f]{40}$' -or $null -eq $record.size -or [long]$record.size -lt 0) {
            throw "Invalid backup file entry: $ext"
        }
        $parts[$ext] = $record
    }
    if (-not $parts.ContainsKey('.uasset')) { throw 'Package has no .uasset.' }
    return $parts
}

function Assert-Bytes {
    param([string]$File, $Record)
    if (-not (Test-Path -LiteralPath $File -PathType Leaf)) { throw "Missing component: $File" }
    Assert-LocalFile $File
    if ((Get-Item -LiteralPath $File).Length -ne $Record.size -or
        (Get-FileHash -LiteralPath $File -Algorithm SHA1).Hash -ine $Record.sha1) {
        throw "File changed since the recorded rebuild: $File"
    }
}

if ((Split-Path -Leaf $Manifest) -ine 'manifest.json') { throw 'Pass the original manifest.json.' }
$before = Read-Snapshot 'manifest.json'
$after = Read-Snapshot 'result.json'
foreach ($field in 'lossId','assetPath','packageFile') {
    if ($before[$field] -cne $after[$field]) { throw "Mismatched backup records: $field" }
}
$archive = Join-Path $root ('Saved/DreamFX/BuildSafety/' + $before.lossId.Substring(0, 16))
if ((Split-Path -Parent $folder) -ine $archive -or (Split-Path -Leaf $folder) -notmatch '^[a-f0-9]{32}$') {
    throw 'Only the original backup inside this project can be restored.'
}
$original = Get-PackageParts $before.files
$current = Get-PackageParts $after.postFiles

# Match the long package name against its actual project or nested plugin mount.
$package = [IO.Path]::GetFullPath($before.packageFile)
$mount, $tail = $before.assetPath.TrimStart('/').Split('/', 2)
$relative = [IO.Path]::GetRelativePath($root, $package).Replace('\', '/')
if ($mount -ieq 'Game') {
    if ($relative -ine "Content/$tail.uasset") { throw 'Package is outside project Content.' }
} else {
    $suffix = "/Content/$tail.uasset"
    if (-not $relative.StartsWith('Plugins/', [StringComparison]::OrdinalIgnoreCase) -or
        -not $relative.EndsWith($suffix, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Package is outside project plugin Content.'
    }
    $plugin = Join-Path $root $relative.Substring(0, $relative.Length - $suffix.Length)
    Assert-LocalFile (Join-Path $plugin "$mount.uplugin")
}

$base = $package.Substring(0, $package.Length - '.uasset'.Length)
$parts = @($extensions | Where-Object { $_ -ne '.uasset' }) + '.uasset'
function Assert-PackageState {
    param([hashtable]$Expected)
    foreach ($ext in $parts) {
        if ($Expected.ContainsKey($ext)) {
            Assert-Bytes "$base$ext" $Expected[$ext]
        } elseif (Test-Path -LiteralPath "$base$ext") {
            throw "Unexpected package component: $base$ext"
        }
    }
}

Assert-PackageState $current
foreach ($ext in $original.Keys) { Assert-Bytes (Join-Path $folder "original$ext") $original[$ext] }
Write-Output ("Restore {0} from {1} verified file(s). Destination: {2}" -f $before.assetPath, $original.Count, $package)
if (-not $Apply) {
    Write-Output 'Preview only. Close the project and repeat with -Apply to restore.'
    return
}

# PowerShell driver targets Win64. Refuse a restore if the active project's
# identity cannot be established or an editor uses the same project.
if (-not $IsWindows) { throw 'Restore with -Apply requires Windows.' }
foreach ($proc in Get-CimInstance Win32_Process -Filter "Name LIKE 'UnrealEditor%.exe'") {
    if (!$proc.CommandLine -or $proc.CommandLine.Replace('/', '\').Contains($projectFile.FullName, [StringComparison]::OrdinalIgnoreCase) -or
        $proc.CommandLine -notmatch '(?i)[a-z]:[\\/].*\.uproject') {
        throw 'Close the project and stop its Unreal commandlets before applying a restore.'
    }
}

# Save the displaced version. Only replace files on the same volume. Replace
# sidecars first and the primary package last. An error rolls back in reverse.
$recovery = Join-Path $folder ('restore-' + [guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($recovery)
$completed = [Collections.Generic.Stack[string]]::new()
foreach ($ext in $original.Keys) {
    $staged = Join-Path $recovery "staged$ext"
    [IO.File]::Copy((Join-Path $folder "original$ext"), $staged)
    Assert-Bytes $staged $original[$ext]
}
Assert-PackageState $current
try {
    foreach ($ext in $parts) {
        $displaced = Join-Path $recovery "displaced$ext"
        $staged = Join-Path $recovery "staged$ext"
        if ($current.ContainsKey($ext)) {
            Assert-Bytes "$base$ext" $current[$ext]
            if ($original.ContainsKey($ext)) {
                [IO.File]::Replace($staged, "$base$ext", $displaced)
            } else {
                [IO.File]::Move("$base$ext", $displaced)
            }
        } elseif ($original.ContainsKey($ext)) {
            [IO.File]::Move($staged, "$base$ext")
        } else { continue }
        $completed.Push($ext)
    }
    Assert-PackageState $original
} catch {
    $reason = $_.Exception.Message
    while ($completed.Count) {
        $ext = $completed.Pop()
        if ($original.ContainsKey($ext)) {
            [IO.File]::Move("$base$ext", (Join-Path $recovery "staged$ext"))
        }
        if ($current.ContainsKey($ext)) {
            [IO.File]::Move((Join-Path $recovery "displaced$ext"), "$base$ext")
        }
    }
    Assert-PackageState $current
    throw "Restore rolled back: $reason"
}
Write-Output "Restored original package. The displaced files are in $recovery"
