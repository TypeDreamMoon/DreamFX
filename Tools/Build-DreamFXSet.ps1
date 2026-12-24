#Requires -Version 7.0
<#
.SYNOPSIS
    Check and build one declared set of DreamShader materials and DreamFX systems.
.DESCRIPTION
    Use -Install once with the sample or a trusted pack. After that, operate on
    the project's editable copies. All names are relative to /Game. No -All.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Project,
    [string]$Engine,
    [string]$Set = (Join-Path $PSScriptRoot '../Examples/Combat/set.json'),
    [switch]$Install,
    [switch]$CheckOnly,
    [switch]$Preview,
    [switch]$Video,
    [ValidateRange(1,120)][int]$FrameRate = 30,
    [string]$Out,
    [string]$Python = 'python',
    [ValidateRange(16,4096)][int]$Width = 1280,
    [ValidateRange(16,4096)][int]$Height = 720,
    [switch]$PlanOnly
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ($CheckOnly -and ($Install -or $Preview)) { throw 'CheckOnly uses the project sources without installing or rendering.' }
if (($Out -or $Video) -and !$Preview) { throw '-Out and -Video are only used with -Preview.' }
$projectFile = Get-Item -LiteralPath $Project
if ($projectFile.PSIsContainer -or $projectFile.Extension -ine '.uproject') { throw 'Expected a .uproject file.' }
$root = $projectFile.DirectoryName
$pack = Get-Item -LiteralPath $Set
$data = Get-Content -LiteralPath $pack.FullName -Encoding utf8 -Raw | ConvertFrom-Json -AsHashtable
if ($data.version -ne 1 -or $data.folder -notmatch '^[\p{L}\p{N}_-]+(?:/[\p{L}\p{N}_-]+)*$' -or
    $data.materials -isnot [array] -or !$data.materials.Count -or $data.systems -isnot [array] -or !$data.systems.Count) {
    throw 'Expected a v1 set with a relative folder, materials and systems.'
}
$shaderDriver = Join-Path $root 'Plugins/DreamShader/.skill/dsc.ps1'
$fxDriver = Join-Path $PSScriptRoot '../.skill/dfx.ps1'
foreach ($driver in $shaderDriver, $fxDriver) {
    if (!(Test-Path -LiteralPath $driver -PathType Leaf)) { throw "Missing driver: $driver" }
}
$common = @('-Project', $projectFile.FullName)
if ($Engine) { $common += @('-Engine', $Engine) }
$folder = $data.folder
$items = [ordered]@{}

function Test-LocalDestination {
    param([string]$File)
    $dir = [IO.Path]::GetFullPath($File)
    while ($dir -ine $root) {
        if (!$dir -or !$dir.StartsWith(($root + [IO.Path]::DirectorySeparatorChar), [StringComparison]::OrdinalIgnoreCase)) {
            throw "Path outside this project: $File"
        }
        if ((Test-Path -LiteralPath $dir) -and ([IO.File]::GetAttributes($dir) -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Refusing to install into a linked directory: $dir"
        }
        $dir = [IO.Path]::GetDirectoryName($dir)
    }
}

# Creating DreamSource on top of a legacy-only project would silently change
# source-root selection on next startup. Refuse before copying a single file.
foreach ($type in 'Shader','FX') {
    $legacy = if ($type -eq 'Shader') { 'DShader' } else { 'DFX' }
    if (!(Test-Path -LiteralPath (Join-Path $root "DreamSource/$type")) -and
        (Test-Path -LiteralPath (Join-Path $root $legacy))) {
        throw "This project still uses $legacy. Migrate it before installing a DreamSource set."
    }
}
foreach ($filename in 'DefaultDreamSource.ini','DefaultEngine.ini') {
    $ini = Join-Path $root "Config/$filename"
    if (!(Test-Path -LiteralPath $ini)) { continue }
    $section = ''
    foreach ($line in Get-Content -LiteralPath $ini -Encoding utf8) {
        if ($line -match '^\s*\[([^\]]+)\]') { $section = $Matches[1]; continue }
        if ($section -notmatch '^/Script/(DreamFXEditor\.DreamFXSourceSettings|DreamShader\.DreamShader(Source)?Settings)$') { continue }
        if ($line -match '^\s*SourceDirectory\s*=\s*(.*)$') {
            $value = $Matches[1].Trim().Replace('\','/')
            if ($value -match 'Path\s*=\s*"([^"]*)"') { $value = $Matches[1] }
            $expected = if ($section -match 'DreamShader') { 'DreamSource/Shader' } else { 'DreamSource/FX' }
            $clean = $value.Trim('"').TrimEnd('/')
            $legacyKey = $section -eq '/Script/DreamShader.DreamShaderSettings' -and $clean -eq 'DShader'
            if (!$legacyKey -and $clean -notin '', $expected) {
                throw "The set driver expects $expected. Check $ini before installing."
            }
        }
    }
}

function Add-Source {
    param([string]$Name,[string]$Type,[string]$Extension)
    if ($Name -notmatch '^[\p{L}\p{N}_-]+$' -or $items.Contains($Name)) { throw "Invalid or duplicate asset name: $Name" }
    $relative = "DreamSource/$Type/$folder/$Name.$Extension"
    $dest = Join-Path $root $relative
    $source = if ($Install) { Join-Path $pack.DirectoryName $relative } else { $dest }
    $asset = Join-Path $root "Content/$folder/$Name.uasset"
    Test-LocalDestination $dest
    Test-LocalDestination $asset
    if ($Install) {
        foreach ($ext in '.uasset','.uexp','.ubulk','.uptnl','.m.ubulk','.upayload') {
            if ((Test-Path -LiteralPath $dest) -or (Test-Path -LiteralPath ([IO.Path]::ChangeExtension($asset, $ext)))) {
                throw "Install would replace an existing source or asset for $Name. Omit -Install to use project sources."
            }
        }
    }
    $text = Get-Content -LiteralPath $source -Raw -Encoding utf8
    if ($Extension -eq 'dfe') {
        if ($text -cnotmatch '(?m)^\s*Emitter\s*\(') { throw "Missing emitter header: $source" }
    } elseif ($Type -eq 'FX') {
        $header = '(?s)\A(?:\s|//[^\r\n]*|/\*.*?\*/)*System\s*\(\s*Name\s*=\s*"' +
            [regex]::Escape("$folder/$Name") + '"\s*,\s*Root\s*=\s*"Game"\s*\)'
        if ($text -cnotmatch $header) { throw "Expected System(Name=""$folder/$Name"", Root=""Game"") in $source" }
    } else {
        $exports = [regex]::Matches($text, '(?m)^\s*export\s+(\w+)\s+(\w+)\s*\(')
        if ($exports.Count -ne 1 -or $exports[0].Groups[1].Value -cne 'void' -or $exports[0].Groups[2].Value -cne $Name) {
            throw "Expected exactly one exported material named $Name in $source"
        }
    }
    $items[$Name] = @{source=$source; dest=$dest; asset=$asset; type=$Type; hash=(Get-FileHash -LiteralPath $source).Hash}
    if ($Extension -eq 'dfe') { Write-Host "$relative (shared emitter)" }
    else { Write-Host "$relative -> /Game/$folder/$Name" }
}

foreach ($name in $data.materials) { Add-Source $name 'Shader' 'dss' }
if ($data.Contains('emitters')) {
    if ($data.emitters -isnot [array]) { throw 'Expected an array of emitter names.' }
    foreach ($name in $data.emitters) { Add-Source $name 'FX' 'dfe' }
}
foreach ($fx in $data.systems) {
    Add-Source $fx.name 'FX' 'dfs'
    if ($fx.frames -isnot [long] -or $fx.frames -lt 1 -or $fx.frames -gt 10000 -or
        ($Preview -and $fx.frames * $FrameRate / 30.0 -gt 10000) -or
        [double]$fx.distance -lt 1 -or [double]$fx.distance -gt 1.e8) { throw "Invalid preview settings for $($fx.name)" }
}
if ($Preview) {
    if (!$Out) { $Out = Join-Path $root ("Saved/DreamFX/Sets/" + [guid]::NewGuid().ToString('N')) }
    if (Test-Path -LiteralPath $Out) { throw "Choose a new preview directory: $Out" }
}
if ($PlanOnly) { Write-Output 'Plan checked. No files written or engines started.'; return }

if ($IsWindows) {
    foreach ($proc in Get-CimInstance Win32_Process -Filter "Name LIKE 'UnrealEditor%.exe'") {
        if ($proc.CommandLine -and $proc.CommandLine.Replace('/', '\').Contains($projectFile.FullName, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Close this project's Unreal processes before building its set."
        }
    }
}
if ($Install) {
    foreach ($item in $items.Values) {
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($item.dest))
        [IO.File]::Copy($item.source, $item.dest, $false)
    }
}

function Invoke-SetDriver {
    param([string]$Driver, [string[]]$Arguments)
    $shell = Join-Path $PSHOME $(if ($IsWindows) { 'pwsh.exe' } else { 'pwsh' })
    & $shell -NoProfile -File $Driver @Arguments @common
    $code = $LASTEXITCODE
    if ($code -ne 0) { throw "Stopped at $($Arguments[0]), exit $code. Correct the project sources and rerun without -Install." }
}

foreach ($item in $items.Values) {
    $verb = if ($item.type -eq 'Shader') { 'check' } else { 'lint' }
    $script = if ($item.type -eq 'Shader') { $shaderDriver } else { $fxDriver }
    Invoke-SetDriver $script @($verb, $item.dest)
}
if ($CheckOnly) { Write-Output 'Set source checks passed.'; return }

# Both drivers must leave assets on disk for the next process to load.
foreach ($item in $items.Values) {
    if ((Get-FileHash -LiteralPath $item.dest).Hash -ne $item.hash) { throw "Edited during checks: $($item.dest)" }
    if ($item.dest.EndsWith('.dfe')) { continue }
    if ($Install -and (Test-Path -LiteralPath $item.asset)) { throw "A package appeared since preflight: $($item.asset)" }
    if ($item.type -eq 'Shader') {
        Invoke-SetDriver $shaderDriver @('compile', $item.dest, '-Force')
    } else {
        Invoke-SetDriver $fxDriver @('build', $item.dest, '-Force')
    }
    if (!(Test-Path -LiteralPath $item.asset -PathType Leaf)) { throw "Missing package: $($item.asset)" }
}
foreach ($fx in $data.systems) {
    Invoke-SetDriver $fxDriver @('verify', $items[$fx.name].dest)
}
if ($Preview) {
    foreach ($fx in $data.systems) {
        $count = [Math]::Max(1, [int][Math]::Round($fx.frames * $FrameRate / 30.0))
        $step = (1.0 / $FrameRate).ToString('R', [Globalization.CultureInfo]::InvariantCulture)
        $take = @('preview', "/Game/$folder/$($fx.name)", '-Frames', $count, '-Step', $step,
            '-Width', $Width, '-Height', $Height, '-Distance', $fx.distance, '-Seed', 42,
            '-Out', (Join-Path $Out $fx.name), '-Python', $Python)
        if ($Video) { $take += '-Video' }
        Invoke-SetDriver $fxDriver $take
    }
    & (Join-Path $PSScriptRoot 'Visual/New-DreamFXGallery.ps1') -Set $pack.FullName -Captures $Out
}
Write-Output "DreamFX set built and verified: /Game/$folder"
