$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$driver = Join-Path $repo '.skill/dfx.ps1'
$fixture = Join-Path $repo ('.tmp/Driver fixture ' + [guid]::NewGuid().ToString('N'))
$uproject = Join-Path $fixture 'Host.uproject'
$otherProject = Join-Path $fixture 'Other/Host.uproject'
$source = Join-Path $fixture 'Particle smoke.dfs'
$editor = Join-Path $fixture 'Engine/Binaries/Win64/UnrealEditor-Cmd.exe'
$common = @{ Project = $uproject; Engine = $fixture }

function Assert-Check([bool]$Check, [string]$Message) {
    if (!$Check) { throw $Message }
}

# Run the real driver with an inert directory in place of an executable. Even if
# alias resolution breaks, this test can never start a real project.
function Get-CimInstance {
    [CmdletBinding()]
    param($ClassName, $Filter)
    $state.running
}
function Invoke-FixtureEditor {
    $state.calls++
    $state.arguments = $args
    if ($args -like '-ExecCmds=Automation RunTests *') {
        $global:LASTEXITCODE = $state.exit
        'LogAutomationCommandLine: Display: Found 1 automation tests based on DreamFX'
        'LogAutomationCommandLine: Display: DreamFX.Read'
        'LogAutomationController: Display: Test Started. Name={Read} Path={DreamFX.Read}'
        'LogAutomationController: Display: Test Completed. Result={Success} Name={Read} Path={DreamFX.Read}'
        'LogAutomationCommandLine: Display: ...Automation Test Queue Empty 1 tests performed.'
        return
    }
    $log = ($args -like '-abslog=*').Substring(8)
    if ($state.lines) { Set-Content -LiteralPath $log -Value $state.lines -Encoding utf8 }
    if ($state.reply) {
        $file = ($args -like '-ResultFile=*').Substring(12)
        Set-Content -LiteralPath $file -Value $state.reply -NoNewline -Encoding utf8
    }
    $global:LASTEXITCODE = $state.exit
}
function Test-Invocation([string[]]$Options, [int]$ExpectedExit = 0, [string]$ErrorText) {
    $state.calls = 0
    $failure = $null
    $parameters = @{ Command = $Options[0] }
    for ($i = 1; $i -lt $Options.Count; $i++) {
        $token = $Options[$i]
        if (!$token.StartsWith('-')) { $parameters.Target = $token }
        elseif ($token -in '-AllowLossyRebuild','-Out') { $parameters[$token.Substring(1)] = $Options[++$i] }
        else { $parameters[$token.Substring(1)] = $true }
    }
    try {
        $state.output = & $driver @parameters @common 6>&1 3>&1
        $code = $LASTEXITCODE
    } catch { $failure = $_.Exception.Message }
    if ($ErrorText) {
        Assert-Check ($failure -match $ErrorText) "Expected '$ErrorText' for $Options, got '$failure'"
    } else {
        Assert-Check (!$failure -and $code -eq $ExpectedExit) "Unexpected exit $code for $Options. $failure"
    }
}

$state = @{ exit = 0; lines = @(); running = @() }
$null = New-Item -ItemType Directory -Path $fixture
try {
    foreach ($dir in $editor, (Join-Path $fixture 'Saved/Logs'), (Split-Path -Parent $otherProject)) {
        $null = New-Item -ItemType Directory -Path $dir -Force
    }
    foreach ($file in $uproject, $otherProject, $source) { Set-Content -LiteralPath $file -Value '{}' -Encoding utf8 }
    Set-Alias -Name $editor -Value Invoke-FixtureEditor
    $strict = @('build', $source, '-StrictGpu')
    foreach ($options in @(
        @('build','-All'), @('info'), @('verify',$source), @('build','script.dfm'), @('build','missing.dfs'),
        @('build',$source,'-Preview'), @('build',$source,'-Incremental'), @('build',$source,'-CleanNew'),
        @('build',$source,'-Force','-AllowLossyRebuild',('a' * 40))
    )) {
        Test-Invocation ($options + '-StrictGpu') -ErrorText 'StrictGpu'
        Assert-Check ($state.calls -eq 0) "Invalid options reached the editor ($options)"
    }

    $state.running = @{CommandLine = 'UnrealEditor.exe -Project="' + $uproject.Replace('\','/') + '"'}
    Test-Invocation $strict -ErrorText 'Close this project'
    Assert-Check ($state.calls -eq 0) 'The open project was launched'
    Test-Invocation @('build', $source, '-Force') -ErrorText 'Close this project'
    Test-Invocation @('corpus', 'DreamFX') -ErrorText 'Close this project'
    Assert-Check ($state.calls -eq 0) 'Ordinary writes must share the active-project check'
    $state.running = @{CommandLine = 'UnrealEditor.exe'}
    Test-Invocation $strict -ErrorText 'Close this project'
    $sibling = Join-Path $fixture 'Alternate.uproject'
    Set-Content -LiteralPath $sibling -Value '{}' -Encoding utf8
    $state.running = @{CommandLine = 'UnrealEditor.exe "' + $sibling + '"'}
    Test-Invocation $strict -ErrorText 'Close this project'

    $alias = Join-Path $fixture 'Alias'
    $null = New-Item -ItemType Junction -Path $alias -Target (Split-Path -Parent $otherProject)
    try {
        $common.Project = Join-Path $alias 'Host.uproject'
        $state.running = @{CommandLine = 'UnrealEditor.exe "' + $otherProject + '"'}
        Test-Invocation $strict -ErrorText 'Close this project'
    } finally {
        $common.Project = $uproject
        if ((Get-Item -LiteralPath $alias).LinkType -ne 'Junction') { throw 'Unexpected fixture link' }
        Remove-Item -LiteralPath $alias
    }
    $state.running = @{CommandLine = 'UnrealEditor.exe "' + $otherProject + '"'}
    . (Join-Path $repo '.skill/dfx-lib.ps1')
    $guard = Enter-DreamFXWriter $uproject
    try {
        Test-Invocation @('build', $source) -ErrorText 'already owns'
        Assert-Check ($state.calls -eq 0) 'A second writer launched in the process detection gap'
    } finally { Exit-DreamFXWriter $guard }
    $complete = 'Commandlet DreamFXStrictGpuBuildCommandlet_0 finished execution (result 0)'
    $ordinary = $complete.Replace('StrictGpuBuild','SafeBuild')
    $passed = 'LogDreamFX: Display: DreamFXValidation {"rhi":"D3D12","strictGpu":true,"succeeded":true,"shaderMap":"Passed"}'
    Test-Invocation @('corpus','DreamFX')
    Assert-Check ($state.arguments -contains '-culture=en') 'Localized automation controller would change result tokens'
    $state.lines = @($ordinary)
    Test-Invocation @('build',$source)
    Assert-Check ($state.arguments -notcontains '-culture=en') 'Corpus culture leaked into normal builds'
    Assert-Check ($state.arguments -contains '-run=DreamFXSafeBuild' -and $state.arguments -contains '-nullrhi') 'Ordinary build changed'
    Test-Invocation $strict 1
    $state.lines = @($complete)
    Test-Invocation $strict -ErrorText 'Missing DreamFXValidation'
    foreach ($bad in $passed.Replace('Passed','Failed'), $passed.Replace('true','"false"'), $passed.Replace('D3D12','Null')) {
        $state.lines = @($passed, $bad, $complete)
        Test-Invocation $strict -ErrorText 'did not confirm'
    }
    $state.lines = @($passed, $complete)
    $state.exit = 7
    Test-Invocation $strict 7
    $state.exit = 0
    Test-Invocation ($strict + @('-Force','-NoSave'))
    Assert-Check ($state.calls -eq 1 -and $state.arguments -notcontains '-nullrhi') 'Strict mode must start one graphics worker'
    foreach ($flag in '-run=DreamFXStrictGpuBuild',"-File=$source",'-StrictGpu','-Force','-NoSave','-d3d12','-AllowCommandletRendering','-RenderOffscreen') {
        Assert-Check ($state.arguments -contains $flag) "Missing argument $flag"
    }
    $request = Join-Path $fixture 'Request 读.json'
    Set-Content -LiteralPath $request -Value '{"action":"outline","nativeApply":true}' -Encoding utf8
    Push-Location -LiteralPath $fixture
    $inFixture = $true
    $relative = Resolve-Path -LiteralPath $request -Relative
    $result = Join-Path $fixture 'Read result.json'
    $native = @('native', $relative, '-Out', (Join-Path (Split-Path -Parent $relative) 'Read result.json'))
    Test-Invocation @('native',$relative) -ErrorText 'request.json'
    Test-Invocation ($native + '-CleanNew') -ErrorText 'Unexpected option'
    Test-Invocation @('native',$relative,'-Out',$relative) -ErrorText 'Choose a new result'
    Test-Invocation @('native',$relative,'-Out',(Join-Path $fixture 'x -NativeApply x.json')) -ErrorText 'Ambiguous native path'
    $state.running = @{CommandLine = 'UnrealEditor-Cmd.exe "' + $uproject + '"'}
    Test-Invocation ($native + '-Apply') -ErrorText 'Close this project'
    Assert-Check ($state.calls -eq 0 -and !(Test-Path -LiteralPath $result)) 'Concurrent native write attempted'
    $state.running = @()
    $state.lines = @($ordinary)
    $state.reply = '{"ok":true,"result":{}}'
    Test-Invocation @('native',$request,'-Out',(Join-Path $fixture 'stale.json')) 1
    $state.lines = @($complete.Replace('StrictGpuBuild','Native'))
    Test-Invocation $native
    Assert-Check ($state.calls -eq 1 -and $state.arguments -notcontains '-NativeApply') 'Native writes must be opt-in'
    foreach ($flag in '-run=DreamFXNative',"-RequestFile=$request","-ResultFile=$result",'-nullrhi') {
        Assert-Check ($state.arguments -contains $flag) "Missing argument $flag"
    }
    Test-Invocation @('native',$request,'-Out',(Join-Path $fixture 'graphics.json'),'-RenderNative')
    foreach ($flag in '-AllowCommandletRendering','-RenderOffscreen','-d3d12') {
        Assert-Check ($state.arguments -contains $flag) "Missing native rendering flag $flag"
    }
    Assert-Check ($state.arguments -notcontains '-nullrhi' -and $state.arguments -notcontains '-NativeApply') 'Rendering changed permissions or selected NullRHI'
    Test-Invocation @('build',$source,'-RenderNative') -ErrorText 'only with native'
    Test-Invocation ($native + '-Apply') -ErrorText 'Choose a new result'
    Assert-Check ($state.calls -eq 0) 'Existing output reached the commandlet'
    foreach ($reply in '', 'bad JSON', '{"ok":"true","result":{}}', '{"ok":false,"ok":true,"result":{}}',
            '{"ok":true}', '{"ok":false,"error":"conflict"}') {
        $state.reply = $reply
        $file = Join-Path $fixture ([guid]::NewGuid().ToString('N') + '.json')
        Test-Invocation @('native',$request,'-Out',$file) 1
    }
    Assert-Check ("$($state.output)" -match 'conflict') 'The JSON error was hidden'
    Assert-Check ((Get-Content -LiteralPath $file -Raw -Encoding utf8) -ceq $state.reply) 'The error envelope changed'
    $state.exit = 8
    $state.reply = '{"ok":true,"result":{}}'
    Test-Invocation @('native',$request,'-Out',(Join-Path $fixture 'crash.json')) 8
    $state.exit = 0
    Test-Invocation @('native',$request,'-Out',(Join-Path $fixture 'applied.json'),'-Apply')
    Assert-Check ($state.arguments -contains '-NativeApply') 'Explicit apply flag was lost'

    # Exercise CI dispatch without invoking any child tools or running this fixture recursively.
    function pwsh {
        $state.steps += ,$args
        $global:LASTEXITCODE = 0
        if ($args[2] -like '*Test-GpuValidation.ps1') {
            $global:LASTEXITCODE = $state.gpuExit
            $state.gpuMarker
        }
    }
    $ci = Join-Path $repo '.skill/ci.ps1'
    $state.steps = @()
    $null = & $ci @common 6>&1
    $code = $LASTEXITCODE
    Assert-Check ($code -eq 0 -and !($state.steps | Where-Object { $_[2] -like '*Test-GpuValidation.ps1' })) 'Default CI launched graphics'
    foreach ($case in @(
        @{ Exit = 9; Marker = 'S03: OK'; Expected = 9 },
        @{ Exit = 0; Marker = 'incomplete'; Expected = 1 },
        @{ Exit = 0; Marker = 'S03: OK'; Expected = 0 }
    )) {
        $state.steps = @()
        $state.gpuExit = $case.Exit
        $state.gpuMarker = $case.Marker
        $output = & $ci @common -StrictGpu 6>&1 3>&1
        $code = $LASTEXITCODE
        $last = $state.steps[-1]
        Assert-Check ($last[2] -like '*Test-GpuValidation.ps1' -and
            ($last[3..6] -join '|') -ceq "-Project|$uproject|-Engine|$fixture") 'Wrong GPU test dispatch'
        $completed = [string[]]$output -contains 'ci: OK'
        Assert-Check ($code -eq $case.Expected -and $completed -eq ($code -eq 0)) "Invalid CI verdict $code / $completed (expected $($case.Expected)): $output"
    }
    Write-Output 'Driver modes passed.'
} finally {
    if ($inFixture) { Pop-Location }
    $relative = [IO.Path]::GetRelativePath($repo, (Resolve-Path -LiteralPath $fixture).ProviderPath)
    if ($relative.Replace('\','/') -cnotmatch '^\.tmp/Driver fixture [a-f0-9]{32}$') { throw "Unexpected fixture path $relative" }
    Remove-Item -LiteralPath $fixture -Recurse -Force
}
