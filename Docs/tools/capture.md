# Capture a Niagara system

`DreamFXCapture` renders an existing Niagara system in an isolated UE preview world. It produces an
ordered PNG sequence and a JSON report for inspection, video encoding or visual regression tests.
Build the asset first, using the same project and engine that will render it. Capture does not save
packages. Use a machine with a supported graphics adapter and driver. A cold shader cache can make the
first run much longer than subsequent runs.

## Preview from the project root

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 preview /DreamFX/Samples/NS_ToonHitSpark `
    -Out Saved/DreamFX/Previews/Sparks -Frames 24 -Step 0.025 -Seed 42
```

Use `-CaptureOnly` to request just the frames and manifest. See [Visual regression](visual-regression.md)
for keyframes, HTML reports and comparison.

## Run the commandlet

From a test host containing the built DreamFX plugin and samples, run the following in PowerShell.
Replace `<EngineDir>` with the engine installation root. Use a new output directory for each run.

```powershell
$ErrorActionPreference = 'Stop'
$editor = '<EngineDir>/Engine/Binaries/Win64/UnrealEditor-Cmd.exe'
$project = (Resolve-Path -LiteralPath 'DreamFXTestHost.uproject').Path
$out = Join-Path (Split-Path -Parent $project) 'Saved/DreamFX/Capture/Smoke'
& $editor $project -run=DreamFXCapture -AllowCommandletRendering -RenderOffscreen `
    -unattended -nosound -nop4 -nosplash -nopause `
    '-Asset=/DreamFX/Samples/NS_DreamFXGpuSmoke' "-OutDir=$out" `
    -Width=1280 -Height=720 -Frames=60 -Warmup=6 '-Step=0.033333333' -Distance=380 -Seed=42
if ($LASTEXITCODE -ne 0) { throw "Capture failed with exit code $LASTEXITCODE" }
```

Keep decimal arguments like `'-Step=0.025'` quoted when invoking the executable from PowerShell.

For the procedural meshes, change the output directory and use
`-Asset=/DreamFX/Samples/NS_DreamFXDynamicMesh -Center=0,0,260 -Distance=2800`.
For the short CPU burst, use `-Asset=/DreamFX/Samples/NS_ToonHitSpark -Center=0,0,35 -Distance=400
-Warmup=0 -Frames=12`. A burst can end before the requested range. An individual blank frame is
permitted.

## Options

| Argument | Default | Meaning |
| --- | --- | --- |
| `-Asset` | required | Niagara package or full object path, such as `/Game/Effects/NS_Hit.NS_Hit`. |
| `-OutDir` | required | Absolute or project-relative path. Existing `capture.json` or `frame_*.png` blocks reuse. |
| `-Frames` | 30 | Number of saved frames, from 1 to 10000. |
| `-Step` | 1/30 | Seconds per world tick, from 0.0001 to 1. |
| `-Warmup` | 0 | Additional whole ticks before the first recorded step, from 0 to 99999. |
| `-Stride` | 1 | Save every Nth tick, from 1 to 10000. Maximum 100000 total ticks per invocation. |
| `-Width`, `-Height` | 640, 360 | Pixels, 16–8192 per side with at most 16777216 pixels in total. |
| `-Center` | `0,0,0` | Camera target in Unreal centimetres, as comma-separated X,Y,Z. The system stays at the origin. |
| `-Distance` | 600 | Camera-to-target distance in centimetres, from 1 to 100000000. |
| `-Yaw`, `-Pitch` | 180, −10 | View direction in degrees. Yaw ranges from −360 to 360 and pitch from −90 to 90. |
| `-FOV` | 45 | Horizontal field of view in degrees, from 1 to 175. |
| `-Background` | `101018` | Six hexadecimal sRGB digits. The report gives the rendered background sample. |
| `-Seed` | unset | Optional nonnegative int32 component seed offset. See below. |

The camera looks down its rotated local +X axis. At yaw 180 and pitch 0 it sits on the +X side of
the target. The preview uses a directional key and fill aligned to the camera, disables
post-processing and anti-aliasing, and writes opaque RGB. Systems that depend on scene geometry, player state, post effects, audio or
other level content can differ from gameplay.

Capture renders a regular view at **every** fixed world step, including skipped frames, so GPU
simulation stages receive render dispatches. Frame `i` starts at index 0 and reports elapsed preview
time `(Warmup + 1 + i * Stride) * Step`. The playback frame rate for real-time video is
`1 / (Step * Stride)`. Asset warm-up, fixed ticks and module-specific timing still apply.

A supplied seed enables system determinism in memory and adds the offset to the asset's own seeds.
It leaves the emitter scripts and their compiled randomness modes intact. The manifest flag
`deterministic` means the system and enabled standard emitters declare deterministic modes. A false
value warns that repeated runs may differ. Even with a true value, GPU scheduling, external data,
materials and drivers can introduce differences. Match camera, time, resolution, seed, RHI and
GPU, and repeat a baseline run before deciding a tolerance.

## Reading the result

A successful command exits with zero, writes `frame_0000.png` onward and records the ordered files
in `capture.json`. Check both the process exit and the current manifest. An unavailable output path,
an existing capture or a failure before commandlet startup can leave no new report.

* The version 1 report contains `ok`, `error`, `asset`, `width`, `height`, `step`, `warmup`,
  `stride`, `center`, `distance`, `yaw`, `pitch`, `fov`, `background`, `backgroundRgb`,
  `seed` (null if omitted), `deterministic`, `rhi`, `gpu`, `hasGpuEmitters`, `startupErrors`,
  `ignoredAtlasErrors` and `frames`.
  Errors may have only partial metadata and partial frames.
* Each frame records `index`, `time` in seconds, `file` relative to the report, `blank` and
  `changedPixels`. The renderer first captures an empty scene with the same camera. A pixel counts
  when any RGB channel differs from that reference pixel by more than two 8-bit levels.
  `backgroundRgb` samples the centre of that empty image.
* `startupErrors` counts errors already logged before the command began. Errors at startup or during
  capture fail the command. The only exception is the missing legacy MoonToon diffuse or specular
  ramp atlas diagnostic when the project explicitly sets the corresponding slot to `None`.
  A source engine can log these two errors at startup or on the first draw in the test host.
  Both stay in the UE log and `ignoredAtlasErrors` counts the exclusions. Materials relying on
  those disabled legacy ramps can sample white. Common warnings during capture about failed
  loads, material compilation or default material substitution also fail the command. These checks
  cannot detect every visual fallback.
* The command also fails if every frame is blank, the RHI is unavailable, the asset cannot run, or a
  readback or write fails. For an all-blank sequence check the individual images and the asset's
  timing, bounds, renderers and scale. Ensure `-AllowCommandletRendering` is present and remove
  `-NullRHI`. Inspect the project log for shader compilation and Niagara diagnostics.

## Regression checks

`DreamFX.Capture.Settings` runs with the standard automation suites. The separate graphics test needs
a built test host, its generated samples and a real RHI. From the host root, after setting
`$editor` and `$project` as above, run

```powershell
pwsh -NoProfile -File Plugins/DreamFX/Tests/Tools/Test-Capture.ps1 -Project $project -Editor $editor
```

It checks timing, ordered names and PNG dimensions, renders a seeded CPU burst twice, exercises
GPU sprites and procedural meshes, and checks failures for an off-camera burst and a null RHI.
On Windows it also samples the fan's vertex colours to catch a moving black fallback material.
It retains images and logs under `Saved/DreamFXAutomation/Capture/` for review.
