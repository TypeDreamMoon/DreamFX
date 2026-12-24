#Requires -Version 7.0
<#
.SYNOPSIS
    Index the independent frame viewers of a rendered DreamFX set.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Set,
    [Parameter(Mandatory)][string]$Captures
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$pack = Get-Content -LiteralPath $Set -Raw -Encoding utf8 | ConvertFrom-Json -AsHashtable
$output = Join-Path (Resolve-Path -LiteralPath $Captures).Path 'index.html'
if (Test-Path -LiteralPath $output) { throw "Gallery already exists: $output" }
$items = foreach ($fx in $pack.systems) {
    $name = $fx.name
    if ($name -notmatch '^[\p{L}\p{N}_-]+$') { throw 'Bad effect name.' }
    $dir = Join-Path $Captures $name
    $view = Get-Content -LiteralPath (Join-Path $dir 'review/report.json') -Encoding utf8 -Raw | ConvertFrom-Json -AsHashtable
    if ($view.version -ne 1 -or $view.asset -cne "/Game/$($pack.folder)/$name" -or !$view.frames.Count -or
        !(Test-Path -LiteralPath (Join-Path $dir 'review/index.html') -PathType Leaf)) {
        throw "Missing or mismatched review for $name"
    }
    $frame = if ($fx.Contains('poster')) {
        $view.frames | Where-Object { $_.pixels -gt 0 } | Sort-Object { [Math]::Abs($_.time - $fx.poster) } | Select-Object -First 1
    } else { $view.frames | Sort-Object { $_.pixels } -Descending | Select-Object -First 1 }
    $image = 'frame_{0:D4}.png' -f $frame.index
    if (!(Test-Path -LiteralPath (Join-Path $dir $image) -PathType Leaf)) { throw "Missing poster: $name/$image" }
    $settings = $view.settings
    [ordered]@{
        name = $name
        label = if ($fx.Contains('label')) { $fx.label } else { $name }
        poster = "$name/$image"
        video = Test-Path -LiteralPath (Join-Path $dir 'review/preview.mp4') -PathType Leaf
        frames = $view.frames.Count
        duration = $view.frames.Count * $settings.step * $settings.stride
        fps = [Math]::Round(1.0 / ($settings.step * $settings.stride), 2)
        width = $settings.width
        height = $settings.height
    }
}
if (!$items) { throw 'No systems to present.' }
$catalog = @{
    title = if ($pack.Contains('title')) { $pack.title } else { $pack.folder }
    takes = @($items | Sort-Object { $_.duration } -Descending -Stable)
} | ConvertTo-Json -Depth 5 -Compress
$template = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'gallery.html') -Encoding utf8 -Raw
$html = $template.Replace('{{catalog}}', $catalog.Replace('<','\u003c'))
$stream = [IO.File]::Open($output, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
try {
    $bytes = [Text.UTF8Encoding]::new($false).GetBytes($html)
    $stream.Write($bytes, 0, $bytes.Length)
} finally { $stream.Dispose() }
Write-Output "Gallery: $output"
