#Requires -Version 7.0
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$restore = Join-Path $repo 'Tools/Recovery/Restore-DreamFXPackage.ps1'
$temp = Join-Path $repo '.tmp'
$root = Join-Path $temp ('recovery-' + [guid]::NewGuid().ToString('N'))
$project = Join-Path $root 'Recovery Test.uproject'
$lossId = 'b' * 40
$backup = Join-Path $root ('Saved/DreamFX/BuildSafety/' + $lossId.Substring(0, 16) + '/' + [guid]::NewGuid().ToString('N'))
$manifest = Join-Path $backup 'manifest.json'
$result = Join-Path $backup 'result.json'
$object = Join-Path $root 'Content/状态/NS_Probe'

function New-TestPart {
    param([string]$Name, [string]$Extension, [string]$Data)
    $path = $Name + $Extension
    Set-Content -LiteralPath $path -Value $Data -Encoding utf8 -NoNewline
    return @{ extension = $Extension; size = (Get-Item -LiteralPath $path).Length; sha1 = (Get-FileHash -LiteralPath $path -Algorithm SHA1).Hash }
}
function Assert-Refusal {
    param([string]$Message)
    try { & $restore -Project $project -Manifest $manifest -Apply | Out-Null }
    catch { if ($_.Exception.Message -like "*$Message*") { return }; throw }
    throw "Expected refusal: $Message"
}
function Assert-Output {
    param([string]$File, [string]$Expected)
    if ((Get-Content -LiteralPath $File -Raw -Encoding utf8) -cne $Expected) { throw "Wrong bytes in $File" }
}

try {
    [void][IO.Directory]::CreateDirectory($backup)
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent $object))
    Set-Content -LiteralPath $project -Value '{}' -Encoding utf8
    $meta = @{version=1; lossId=$lossId; assetPath='/Game/状态/NS_Probe'; packageFile="$object.uasset".Replace('\','/')}
    $old = Join-Path $backup 'original'
    $files = @((New-TestPart $old '.uasset' 'before'), (New-TestPart $old '.ubulk' 'old bulk'))
    $post = @((New-TestPart $object '.uasset' 'after'), (New-TestPart $object '.uexp' 'new export'))
    $meta + @{files=$files} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $manifest -Encoding utf8
    $meta + @{postFiles=$post} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $result -Encoding utf8
    & $restore -Project $project -Manifest $manifest | Out-Null
    Assert-Output "$object.uasset" 'after'
    $null = New-TestPart $old '.ubulk' 'damaged'
    Assert-Refusal 'File changed'
    $null = New-TestPart $old '.ubulk' 'old bulk'
    $null = New-TestPart $object '.uexp' 'user edit'
    Assert-Refusal 'File changed'
    $null = New-TestPart $object '.uexp' 'new export'
    $meta.assetPath = '/Game/Other'
    $meta + @{files=$files} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $manifest -Encoding utf8
    Assert-Refusal 'Mismatched backup'
    $meta + @{postFiles=$post} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $result -Encoding utf8
    Assert-Refusal 'outside project Content'
    $meta.assetPath = '/Game/状态/NS_Probe'
    $meta + @{files=$files} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $manifest -Encoding utf8
    $meta + @{postFiles=$post} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $result -Encoding utf8
    if ($IsWindows) {
        # The fixture is never open in an editor. Control the inventory explicitly:
        # unrelated editor processes can exit while WMI reads their command lines.
        function Get-CimInstance {
            param([string]$ClassName, [string]$Filter)
            if ($ClassName -ne 'Win32_Process' -or $Filter -notlike '*UnrealEditor*') {
                throw 'Unexpected process check'
            }
            return $fixtureEditor
        }
        $fixtureEditor = [pscustomobject]@{CommandLine = $null}
        Assert-Refusal 'Close the project'
        $fixtureEditor.CommandLine = 'UnrealEditor.exe "' + $project.Replace('\','/') + '"'
        Assert-Refusal 'Close the project'
        Assert-Output "$object.uasset" 'after'
        $fixtureEditor.CommandLine = 'UnrealEditor-Cmd.exe "' + (Join-Path $root 'Other.uproject') + '"'
        $hold = [IO.File]::Open("$object.uasset", 'Open', 'Read', 'Read')
        try { Assert-Refusal 'Restore rolled back' } finally { $hold.Dispose() }
        Assert-Output "$object.uasset" 'after'
        Assert-Output "$object.uexp" 'new export'
        if (Test-Path -LiteralPath "$object.ubulk") { throw 'Rollback incomplete' }
        & $restore -Project $project -Manifest $manifest -Apply | Out-Null
        Assert-Output "$object.uasset" 'before'
        Assert-Output "$object.ubulk" 'old bulk'
        if (Test-Path -LiteralPath "$object.uexp") { throw 'Extra component left over' }
        Assert-Refusal 'Missing component'
    }
    Write-Output 'DreamFX package recovery checks passed.'
} finally {
    $folder = Get-Item -LiteralPath $root -ErrorAction SilentlyContinue
    if ($folder -and $folder.Parent.FullName -eq $temp -and $folder.Name -match '^recovery-[a-f0-9]{32}$') {
        Remove-Item -LiteralPath $folder.FullName -Recurse -Force
    }
}
