# Rendering previews and checking visual changes

`preview` starts a rendering UE process and reads an already saved Niagara system. The editor's
unsaved state stays out of the test. `visual-diff` compares two existing capture directories without UE.
Both work through `Plugins/DreamFX/.skill/dfx.ps1` from a project with a matching DreamFX editor binary.

The commandlet needs a real RHI. For reports use Python 3.10+ with Pillow and NumPy, optionally
selected with `-Python <executable>`. The raw capture needs neither library. No driver installs software.

## Build and preview one source

With the project editor closed, pass `-Preview` to a single system build. The builder reports the
resolved output package after the save succeeds. A second process renders that exact package,
including when the builder found it up to date. A refused build cannot show an old asset as a new result.
`-All`, `-NoSave`, `-CleanNew` and approval of a lossy rebuild are incompatible with this mode.

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 build DreamSource/FX/Effects/NS_Sparks.dfs -Force -Preview -Frames 30 -Seed 42
```

## Inspect a first effect

```powershell
$dfx = 'Plugins/DreamFX/.skill/dfx.ps1'
& $dfx preview /DreamFX/Samples/NS_ToonHitSpark -Frames 24 -Step 0.025 -Seed 42
```

The output defaults to a new directory under `Saved/DreamFX/Previews`. An explicit `-Out` must name
a **new** directory. See [capture](capture.md) for frame timing and GPU behavior. `-Frames`, `-Step`,
`-Stride`, `-Warmup`, `-Width`, `-Height`, `-Center 'X,Y,Z'`, `-Distance`, `-Pitch`, `-Yaw`, `-FOV`,
`-Background RRGGBB` and `-Seed` pass through to the renderer. `-CaptureOnly` stops after the PNGs
and `capture.json`. For a normal preview, open `review/index.html` locally. The timeline, arrow
keys and play control navigate the images. `review/keyframes.jpg` selects one pose per slightly overlapping interval
(six by default, configurable with `-Tiles`). The score uses the summed contrast of foreground
pixels against the backdrop and reduces the weight of frames close to the previous selection.
This helps distinguish short strikes from large, dim afterglows. The sheet is a navigation aid. Comparison
uses **every** captured PNG. Keep the frames and the review folder together.

## Export a movie

Add `-Video` to a preview, a system build with `-Preview`, or an offline comparison. FFmpeg with
libx264 must be on PATH. The report will include a silent `preview.mp4` at the captured time step,
with a button to open it. The MP4 is for playback. Analysis uses the uncompressed RGB samples
decoded from the PNGs. `-CaptureOnly` skips the report and video.

## Compare an original and its mirror

```powershell
& $dfx preview /Game/Decompiled/FX/NS_Spark -ReferenceAsset /Game/FX/NS_Spark -Seed 42 -Frames 30
```

This captures the reference, a second reference replay and the candidate under one new directory.
Inspect `review/report.json` for measurements. The viewer starts at the first flagged frame or the
largest visible pose. Select *Difference* for the maximum absolute channel delta, amplified 5×.

## Compare builds over time

Keep the base images from a known good build. Store them separately from generated assets and use
the same engine, GPU, RHI, camera, timing and seed. To score an existing pair, run the following
with actual capture folders containing `capture.json`.

```powershell
& $dfx visual-diff Saved/Candidate -Baseline Saved/Original -Control Saved/OriginalReplay -Out Saved/Review
```

`-Control` is the independent second recording of the baseline. Both `-Baseline` and `-Control` can
also be passed to `preview` to capture just the candidate. A CI step should inspect the report as
well as the process exit. There is no implicit baseline update.

| Exit | Verdict | Interpretation |
| --- | --- | --- |
| 0 | preview | A visible sequence was rendered |
| 0 | exact | All sampled RGB values match |
| 0 | within-tolerance | Every frame passed the configured thresholds |
| 1 | regression | At least one frame failed a threshold |
| 3 | inconclusive | The reference fails its own replay, or different results need a replay |
| nonzero without a valid verdict | failed | Check the engine log, manifest, settings and frame set |

## Stationary frames and incompatible views

When every RGB sample in a multi-frame reference or control is identical over time,
the comparison is inconclusive. A frozen candidate against a moving, repeatable
reference is a regression. The report names each stationary sequence, the first
threshold failure and the frame with the largest channel difference. A standalone
preview can still show a static pose. A single frame cannot establish motion.

Live CPU checks use an editor scene capture. The offscreen commandlet uses a regular
perspective view so it can service GPU simulation. The comparison rejects mixed view
types. Older manifests without a `view` field came from the offscreen path.

## Metric definitions

RGB values are measured in the saved 8-bit PNGs, using the empty scene's recorded color.
A pixel belongs to the silhouette if any channel differs from that background by more than
`-Noise` (default 6). The error domain includes the union of both silhouettes and all pixels
where the maximum channel difference exceeds that same noise threshold. This keeps small effects
measurable against a large dark surround. Each frame must satisfy all three conditions.

- The mean absolute channel error in the domain is at most `-MaxMAE` (default 2 out of 255).
- The fraction of the domain exceeding the noise threshold is at most `-MaxChanged` (default 0.02).
- Silhouette intersection divided by union is at least `-MinOverlap` (default 0.97). Two empty
  silhouettes agree. A wholly blank run is rejected.

These are review defaults. Color space, temporal sampling, the graphics driver, the backdrop and
assets that read world time can change visibility. The report includes bounds, centroid,
foreground brightness and the first and last **sampled** visible times. A passing result is limited
to the observed camera and frames. Use [asset comparison](asset-comparison-and-export.md) for
stored data, including changes that have no visible effect here.

Run `python -B Tests/Tools/test_visual.py` in the plugin directory for offline regression fixtures.
