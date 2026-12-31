---
title: Build, review and recover a Niagara effect
description: Three exercises for a UE 5.8 test project with concrete ownership, playback and recovery checks.
---

# Build, review and recover a Niagara effect

Use a separate UE 5.8 project with a rebuilt DreamFX editor plugin. Run commands
from the project directory in PowerShell 7. Close that project's editor before
each command-line exercise. The middle exercise runs inside the editor.

## Build Astral Iris from source

Enable DreamShader 2.2 alongside DreamFX and Niagara. Reserve the sample's
`DreamFXCombat` source and asset paths. The installer checks for conflicts.
Keep an existing installation and omit `-Install` when rebuilding it.

```powershell
$ErrorActionPreference = 'Stop'
$Project = (Resolve-Path -LiteralPath 'Demo.uproject').Path
$Engine = '<UE 5.8 root>'
& pwsh -NoProfile -File Plugins/DreamFX/Tools/Build-DreamFXSet.ps1 -Project $Project -Engine $Engine -Install -Preview -FrameRate 30 -Width 960 -Height 540
$code = $LASTEXITCODE
if ($code) { throw "Set build failed with exit code $code" }
```

The [sample gallery](../../Examples/Combat/README.md) contains four effects.
Play the 3.1-second combo and inspect the burst near 1.87 seconds. Four materials
and eight shared emitters supply the systems. The fragments remain source files.

To test sharing on a disposable installation, read `E_IrisMotes.dfe` at
`/setting/RandomSeed` using [readScope](../tools/source-scopes.md). Its consumers
are Seal and Combo. In the project copy, change the seed from `72` to `73`.
Before rebuilding, `verify` on each of those two systems should report
[DFX7002](../diagnostics/DFX7xxx.md#dfx7002). Cross should still verify.
Use `build <file.dfs> -Incremental` for the consumers. Verify them again, then
read the Motes emitter's asset settings. Both systems should show `73`.
For a change limited to one consumer, use an emitter override in that system.

## Preview a single change on a native effect

1. In the Content Browser, choose a saved, unmanaged CPU Niagara system in
   `/Game/` with an enabled Gravity Force module, a literal Gravity vector
   and rapid iteration parameters. Open **DreamFX ▸ Preview in DreamFX Workbench**.
2. Open **Review ▸ Asset outline**. Identify the intended emitter and
   particle-update module. Select its Gravity input. In **Fields**, search for
   `Gravity`, then return to **Details**.
3. Change only Z. For example, try `(0, 0, -460)` if the original is
   `(0, 0, -530)`. Keep **Allow native transaction** off. Select **Review edit**,
   confirm the values and destination, then **Apply to copy**.
4. Check the new trajectory in the viewport. **Reload** restores the original.
   Its saved bytes and dirty flag should be unchanged. A missing or linked input,
   ambiguous module, or unsupported renderer state deserves inspection in Niagara.

See [review and selective save](../tools/workbench-review.md) for the separate
live transaction. For a managed effect use **Source outline**. A source edit,
an in-memory transaction and an asset save have distinct receipts.

## Diagnose and recover a GPU failure

Use a Windows D3D12 test project. The following script reserves fresh outputs and
keeps every source variant and log under `Saved/DreamFX/S03/<run>`.

```powershell
$ErrorActionPreference = 'Stop'
& pwsh -NoProfile -File Plugins/DreamFX/Tests/Tools/Test-GpuValidation.ps1 -Project $Project -Engine $Engine
$code = $LASTEXITCODE
if ($code) { throw "GPU checks failed with exit code $code" }
```

Compare the four failure cases `Bad1`, `Bad2`, `Changed` and `WarmOriginal`.
The first symbol fails twice. The replacement changes the symbol without
changing the error count. Replaying the first variant must identify the first
symbol again. The hashes and write times of the last successful package stay
fixed during these failures. `Recovered` requires a current compute ShaderMap.

Look for all eleven checked cases, the final `S03: OK` and exit zero.
[Strict compilation](../tools/strict-gpu-driver.md) and
[frame comparison](../tools/visual-regression.md) cover different failure modes.
A [loss refusal](../tools/build-safety.md) during an ordinary project rebuild
requires a review of the original. Preserve both versions before using
[recovery](../tools/recovery.md).
