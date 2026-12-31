# Requires the test host with the DreamFX samples already built and a real graphics adapter.
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string]$Project,
    [Parameter(Mandatory)] [string]$Editor
)
$ErrorActionPreference = 'Stop'
$Project = (Resolve-Path -LiteralPath $Project).Path
$Editor = (Resolve-Path -LiteralPath $Editor).Path
$Root = Join-Path (Split-Path -Parent $Project) ('Saved/DreamFXAutomation/Capture/' + [guid]::NewGuid().ToString('N'))
New-Item -Path $Root -ItemType Directory | Out-Null

function Invoke-CaptureTest {
    param([string]$Name, [string]$System, [string[]]$Camera, [switch]$ExpectBlank, [switch]$NoRhi)
    $Out = Join-Path $Root $Name
    $Log = Join-Path $Root "$Name.log"
    $Mode = if ($NoRhi) { '-NullRHI' } else { '-AllowCommandletRendering', '-RenderOffscreen' }
    & $Editor $Project -run=DreamFXCapture @Mode -unattended -nosplash -nosound -nop4 -nopause -Multiprocess `
        "-abslog=$Log" "-OutDir=$Out" "-Asset=/DreamFX/Samples/$System" `
        -Width=640 -Height=360 -Warmup=2 -Stride=2 '-Step=0.025' -Frames=4 -Seed=42 @Camera |
        Select-String -Pattern 'LogDreamFXCapture:|Critical error:|Fatal error:' | Out-Host
    $Code = $LASTEXITCODE
    $Report = Get-Content -LiteralPath (Join-Path $Out 'capture.json') -Encoding utf8 -Raw | ConvertFrom-Json
    $ShouldPass = -not ($ExpectBlank -or $NoRhi)
    if (($Code -eq 0) -ne $ShouldPass -or $Report.ok -ne $ShouldPass) {
        throw "$Name exited $Code ($($Report.error)). See $Log"
    }
    if ($NoRhi) {
        if ($Report.error -notmatch 'RHI' -or $Report.frames.Count -ne 0) { throw 'Missing RHI diagnostic' }
        return
    }
    if ($Report.frames.Count -ne 4 -or $Report.width -ne 640 -or $Report.height -ne 360 -or
        $Report.seed -ne 42 -or $Report.backgroundRgb.Count -ne 3 -or
        $Report.hasGpuEmitters -ne ($System -ne 'NS_ToonHitSpark')) {
        throw "$Name has unexpected metadata"
    }
    for ($Channel = 0; $Channel -lt 3; $Channel++) {
        $Expected = [Convert]::ToInt32($Report.background.Substring(2 * $Channel, 2), 16)
        if ([Math]::Abs($Report.backgroundRgb[$Channel] - $Expected) -gt 2) {
            throw "$Name rendered background differs from requested sRGB colour"
        }
    }
    $Hashes = foreach ($Index in 0..3) {
        $Frame = $Report.frames[$Index]
        if ($Frame.index -ne $Index -or $Frame.file -cne ('frame_{0:D4}.png' -f $Index) -or
            [Math]::Abs($Frame.time - (3 + 2 * $Index) * 0.025) -gt 1e-6 -or
            $Frame.blank -ne ($Frame.changedPixels -eq 0) -or $Frame.blank -ne [bool]$ExpectBlank) {
            throw "$Name unexpected frame $Index"
        }
        $Png = Join-Path $Out $Frame.file
        $Bytes = [IO.File]::ReadAllBytes($Png)
        if ($Bytes.Length -lt 24 -or [Convert]::ToHexString($Bytes, 0, 24) -cne '89504E470D0A1A0A0000000D494844520000028000000168') {
            throw "Invalid PNG or dimensions in $Png"
        }
        if ($IsWindows -and $System -eq 'NS_DreamFXDynamicMesh') {
            # The fan silhouette still moves if the renderer uses a temporary black fallback.
            # Check for the sample's pink vertex colours inside its central region.
            Add-Type -AssemblyName System.Drawing
            $Image = [Drawing.Bitmap]::new($Png)
            try {
                $Pink = 0
                for ($X = 250; $X -lt 390; $X += 8) {
                    for ($Y = 150; $Y -lt 230; $Y += 8) {
                        $Pixel = $Image.GetPixel($X, $Y)
                        if ($Pixel.A -ne 255) { throw "Unexpected transparency in $Png" }
                        if ($Pixel.R -gt 100 -and $Pixel.R -gt $Pixel.G + 20) { $Pink++ }
                    }
                }
                if ($Pink -lt 10) { throw "Missing fan vertex colours in $Png" }
            } finally {
                $Image.Dispose()
            }
        }
        (Get-FileHash -LiteralPath $Png).Hash
    }
    if ($ExpectBlank) {
        if ($Report.error -notmatch 'blank') { throw 'Missing blank sequence diagnostic' }
    } elseif (($Hashes | Sort-Object -Unique).Count -lt 2) {
        throw "$Name rendered a frozen sequence"
    }
    return $Hashes
}

Write-Host "Capture test artifacts are saved in $Root"
$Cpu = Invoke-CaptureTest 'CPU' 'NS_ToonHitSpark' @('-Distance=400', '-Center=0,0,35')
$Repeat = Invoke-CaptureTest 'CPU repeat' 'NS_ToonHitSpark' @('-Distance=400', '-Center=0,0,35')
if (($Cpu -join ',') -cne ($Repeat -join ',')) { throw 'Same-machine seeded CPU replay changed' }
Invoke-CaptureTest 'GPU' 'NS_DreamFXGpuSmoke' @('-Distance=380', '-Background=000000') | Out-Null
Invoke-CaptureTest 'Mesh' 'NS_DreamFXDynamicMesh' @('-Distance=2800', '-Center=0,0,260') | Out-Null
Invoke-CaptureTest 'Empty' 'NS_ToonHitSpark' @('-Center=0,100000,0', '-Background=F3E8D2') -ExpectBlank | Out-Null
Invoke-CaptureTest 'Unavailable' 'NS_ToonHitSpark' -NoRhi
Write-Host 'Test-Capture: OK'
