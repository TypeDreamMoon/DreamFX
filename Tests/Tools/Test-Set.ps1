#Requires -Version 7.0
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$temp = Join-Path $repo '.tmp'
$base = Join-Path $temp ('set-' + [guid]::NewGuid().ToString('N'))
$project = Join-Path $base 'Game Host/Game.uproject'
$plugin = Join-Path $base 'Game Host/Plugins/DreamFX'
$runner = Join-Path $plugin 'Tools/Build-DreamFXSet.ps1'
$set = Join-Path $base 'Sample/set.json'
$destination = Join-Path $base 'Game Host/DreamSource/FX/Fire/NS_Trace.dfs'
$fx = Join-Path $base 'Sample/DreamSource/FX/Fire/NS_Trace.dfs'
$shader = Join-Path $base 'Sample/DreamSource/Shader/Fire/M_Foil.dss'
function Write-Fixture {
    param([string]$Name, [string]$Text)
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Name))
    Set-Content -LiteralPath $Name -Value $Text -Encoding utf8
}
function Expect-Error {
    param([string]$Expected)
    try { & $runner -Set $set -Project $project -PlanOnly -Install }
    catch { if ($_.Exception.Message.Contains($Expected)) { return }; throw }
    throw "Expected refusal containing $Expected"
}
try {
    Write-Fixture $project '{}'
    Write-Fixture (Join-Path $base 'Sample/DreamSource/FX/Fire/E_Tail.dfe') 'Emitter(Name="Fire/E_Tail", Root="Game"){}'
    Write-Fixture $set '{"version":1,"folder":"Fire","materials":["M_Foil"],"emitters":["E_Tail"],"systems":[{"name":"NS_Trace","frames":15,"distance":500}]}'
    Write-Fixture $shader 'export void M_Foil(inout material m) {}'
    Write-Fixture $fx 'System(Name="Fire/NS_Trace", Root="Game"){}'
    $stub = @'
param($Verb,$Target,$Project,[switch]$Force)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $Project
$package = Join-Path $root ('Content/Fire/' + [IO.Path]::GetFileNameWithoutExtension($Target) + '.uasset')
Add-Content -LiteralPath (Join-Path $root 'verbs.txt') -Value $Verb -Encoding utf8
if ($Verb -eq 'build' -and !(Test-Path -LiteralPath (Join-Path $root 'Content/Fire/M_Foil.uasset'))) { exit 2 }
if ($Verb -in 'build','compile') {
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($package))
    Set-Content -LiteralPath $package -Value 'test fixture' -Encoding utf8
}
exit 0
'@
    Write-Fixture (Join-Path $plugin '.skill/dfx.ps1') $stub
    Write-Fixture (Join-Path $base 'Game Host/Plugins/DreamShader/.skill/dsc.ps1') $stub
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($runner))
    Copy-Item -LiteralPath (Join-Path $repo 'Tools/Build-DreamFXSet.ps1') -Destination $runner
    & $runner -Set $set -Project $project -PlanOnly -Install
    if (Test-Path -LiteralPath $destination) { throw 'Plan created a source' }
    Write-Fixture $fx 'System(Name="Other/NS_Trace", Root="Game"){}'
    Expect-Error 'Expected System'
    Write-Fixture $fx 'System(Name="Fire/NS_Trace", Root="Game"){}'
    Write-Fixture $shader 'export void M_Other(inout material m) {}'
    Expect-Error 'Expected exactly one'
    Write-Fixture $shader 'export void M_Foil(inout material m) {}'
    & $runner -Set $set -Project $project -Install
    $verbs = (Get-Content -LiteralPath (Join-Path $base 'Game Host/verbs.txt') -Encoding utf8) -join ','
    if ($verbs -ne 'check,lint,lint,compile,build,verify') { throw "Unexpected stages: $verbs" }
    Write-Fixture $destination '// local modification'
    Expect-Error 'Install would replace'
    if ((Get-Content -LiteralPath $destination -Encoding utf8) -cne '// local modification') { throw 'Install overwrote a source' }
    Write-Fixture (Join-Path $base 'Game Host/Config/DefaultDreamSource.ini') "[/Script/DreamFXEditor.DreamFXSourceSettings]`nSourceDirectory=MyFX"
    Expect-Error 'expects DreamSource/FX'
    # Gallery reads saved capture settings, including frame rates other than 30 Hz.
    $gallery = Join-Path $base 'Captured'
    $manifest = Join-Path $base 'Gallery.json'
    Write-Fixture $manifest '{"version":1,"title":"Test </script>","folder":"Fire","systems":[{"name":"NS_Trace"},{"name":"NS_Flame","poster":0.033}]}'
    foreach ($name in 'NS_Trace','NS_Flame') {
        $frames = @(@{index=0; pixels=1; time=0.016})
        if ($name -eq 'NS_Flame') { $frames += @{index=1; pixels=2; time=0.033} }
        $run = @{version=1;asset="/Game/Fire/$name";settings=@{width=320;height=180;step=1.0/60;stride=1};frames=$frames}
        Write-Fixture (Join-Path $gallery "$name/review/report.json") ($run | ConvertTo-Json -Depth 4)
        Write-Fixture (Join-Path $gallery "$name/review/index.html") 'preview'
        Write-Fixture (Join-Path $gallery "$name/frame_0000.png") 'frame 0'
        Write-Fixture (Join-Path $gallery "$name/frame_0001.png") 'frame 1'
    }
    & (Join-Path $repo 'Tools/Visual/New-DreamFXGallery.ps1') -Captures $gallery -Set $manifest
    $html = Get-Content -LiteralPath (Join-Path $gallery 'index.html') -Encoding utf8 -Raw
    $json = [regex]::Match($html, '<script id="catalog" type="application/json">(.*)</script>').Groups[1].Value
    $catalog = $json | ConvertFrom-Json
    if ($json.Contains('</script>') -or $catalog.takes[0].poster -ne 'NS_Flame/frame_0001.png' -or
        $catalog.takes[0].fps -ne 60 -or $catalog.takes[0].video -or $catalog.takes.Count -ne 2) { throw 'Bad gallery order or poster' }
    Write-Output 'Set preflight, stage ordering, preservation and gallery checks passed.'
} finally {
    $folder = Get-Item -LiteralPath $base -ErrorAction SilentlyContinue
    if ($folder -and $folder.Parent.FullName -eq $temp -and $folder.Name -match '^set-[a-f0-9]{32}$') {
        Remove-Item -LiteralPath $folder.FullName -Recurse -Force
    }
}
