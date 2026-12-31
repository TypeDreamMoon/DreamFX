---
name: dream-fx-preview
description: Render a saved Niagara system into keyframes, inspect a DreamFX change or compare its appearance against a second capture.
---

# Render and review a system

Use a rendering-capable Unreal host with the same content plugins and materials as the effect.
For the defaults below, the project has DreamFX in Plugins/DreamFX. The driver uses Python 3 with
Pillow and NumPy for reports. With `-CaptureOnly` it only requests UE's images and capture JSON.

1. Get the **saved** long asset name. `Root="Game", Name="FX/NS_Spark"` maps to
   `/Game/FX/NS_Spark`. A preview does not build or save the system. If a new build is required,
   follow [dream-fx-verify](../dream-fx-verify/SKILL.md) in an isolated host first. Never grant
   permission to discard data to get a picture.
2. Capture into a new directory. Omit `-Out` for a unique run under Saved/DreamFX/Previews.

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 preview /DreamFX/Samples/NS_ToonHitSpark -Frames 24 -Step 0.025 -Seed 42
```

3. Read `capture.json`, open `review/keyframes.jpg` and inspect important frames at full size.
   Check the silhouette, timing, clipping, material appearance and whether the peak fits the frame.
   An empty frame can be part of a fade. A fully empty capture cannot be accepted.
4. To validate a round trip, capture the original twice and the saved mirror once.

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 preview /Game/Decompiled/FX/NS_Spark -ReferenceAsset /Game/FX/NS_Spark -Frames 24 -Seed 42
```

5. Read `review/report.json`. Inspect any failing frame and the reference replay before drawing a
   conclusion. Report the environment, settings, paths and limitations. Exit 1 with a regression
   report means a threshold was exceeded. A nonzero exit with no valid report is a failed run.
   Exit 3 with an inconclusive report needs a reproducible reference. Keep the original settings
   when checking a change. Do not accept a new baseline or raise thresholds without approval.

[Capture options and scoring](../../Docs/tools/visual-regression.md)
