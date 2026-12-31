# Compile and inspect frames

All three operations accept the exact mounted path of an existing Niagara system.
They use private copies. The original can be dirty. The workbench's temporary tuning
overrides are separate from the live asset. The default validation mode is `cpu`.

```json
{"action":"compile","asset":"/DreamFX/Samples/NS_DreamFXGpuSmoke.NS_DreamFXGpuSmoke","validation":"strictGpu"}
```

Read `compileReport` for VM, translation, ShaderMap, material and diagnostic evidence.
A successful compile alone leaves the frame status at `NotRun`. A strict GPU request
requires an enabled compute emitter and a supported graphics RHI. See
[GPU validation](gpu-validation.md) for failure and recovery behavior.

## Inspect an animated burst

```json
{"action":"preview","asset":"/DreamFX/CheatSheet/NS_CheatSheetSparks.NS_CheatSheetSparks"}
```

The frame check uses a fixed camera at distance 600, 45° horizontal field of view,
yaw 180° and pitch −10°. It uses seed offset 42, steps at 60 Hz and reads every
second tick from 2 through 24 at 448 × 252. It records visible pixel counts against
an empty view. All-blank and frozen sequences cannot establish a passing preview.
Adjust the camera and duration with the [capture driver](capture.md) for larger
scenes or effects that start later.

## Compare the same effect across assets

```json
{"action":"visualDiff","asset":"/Game/Tests/NS_SparksCandidate.NS_SparksCandidate","reference":"/Game/Tests/NS_SparksOriginal.NS_SparksOriginal","saveFrames":true}
```

On a closed project, use a new output filename. The render switch and write permission
are independent.

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 native comparison.json -Out result.json -RenderNative -Apply
```

The default is memory only. `saveFrames: true` requires `-Apply` on the driver or
`nativeApply: true` on the file Bridge and editor library. It creates a fresh directory
under `Saved/DreamFX/Observations` and returns its path. Callers cannot redirect it.
The [DreamMCP](dreammcp.md) actions accept only in-memory checks. A live editor
owns the current RHI frame. Use the offscreen commandlet for GPU sequences. Editor
and commandlet results record distinct view types and must be compared separately.
The editor query waits for material compilation before sampling, which can delay the
first response. Do not submit a second job while the first is running.

The reference is simulated twice in separate worlds, then the candidate is simulated
once. A stable comparison requires exactly equal RGB samples in the control replay.
`baselineReplay` and `comparison` give the first different frame, the frame with the
largest sum of channel errors, and per-frame counts and errors. A result of `exact`
refers to these sampled frames only. `different`, `blank`, `frozen`, `inconclusive`,
`compileFailed` and `unavailable` are unsuccessful outcomes. Review saved captures
with [visual-diff](visual-regression.md) for thresholds and amplified differences.
