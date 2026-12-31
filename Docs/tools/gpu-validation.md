# Niagara GPU compile validation

Use a graphics-capable Windows host with Unreal Engine 5.8 and an idle project. Choose one
system source with an enabled GPU emitter. Run the build from the project root.

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 build Plugins/DreamFX/DreamSource/FX/Samples/NS_DreamFXGpuSmoke.dfs -StrictGpu -Force
```

The strict commandlet entry point is `-run=DreamFXStrictGpuBuild -StrictGpu`. It requires
a current compute shader for the active graphics target. A CPU-only system or a system
with only disabled GPU emitters fails this request with `NotApplicable`. A NullRHI host
returns `Unavailable` for an enabled GPU emitter. An ordinary headless build can still
validate CPU code and GPU translation in that environment.

A failed strict compile stops before the generator records its success stamp or saves the
system package. `-Force` bypasses freshness only. The [rebuild safety review](build-safety.md)
still applies. A compile report describes a single attempt. The generator can compile again
after resolving renderer bindings. Check the last report **and** the commandlet result,
since later validation or saving can still fail.

## Reading the result

A `LogDreamFX` line starting with `DreamFXValidation` carries compact JSON. The adapter exposes
the same object through `FCompileStateInfo::Validation.ToJson()`.

| Field | Meaning |
| --- | --- |
| `system`, `rhi`, `target` | System object path, RHI name and shader format. The target is empty without a rendering RHI. |
| `strictGpu`, `succeeded` | Requested policy and outcome of this compile attempt. |
| `cpuVm` | CPU script status, VM bytecode and installed compile ID against the live graph. |
| `gpuTranslation` | Current GPU script IDs and translated HLSL on each combined compute script. Particle stubs do not require CPU bytecode. |
| `shaderMap` | Finished, valid and complete compute maps covering the active permutations and matching the script and target. |
| `gpuScripts` | Per-emitter script path, HLSL character count, target platform, permutation count, checks, raw errors and warnings. Niagara may spell an error as `err0r`. |
| `gpuScripts[].idMismatches` | Which target, shader resource or map ID comparisons failed against the installed VM. |
| `gpuScripts[].initialIdMismatches` | First-pass differences if Niagara recompiled the affected scripts against settled parameters. Final map checks remain mandatory. |
| `gpuScripts[].diagnosticRetry` | A strict check with valid translation, a failed map and no compiler text can ask Niagara to compile the same HLSL on a separate resource. `RecoveredErrors` identifies the additional diagnostics. A retry can never turn the original failure into success. |
| `disabledGpuEmitters` | Handles deliberately excluded from the GPU checks. |
| `executableErrors` | Missing, stale or failed scripts, with owner and available messages. |
| `newShaderErrors` | Present when a comparable pre-edit snapshot was supplied. Compares the owner, script and exact message, preserving duplicate counts. Even an unchanged error still fails the strict check. |
| `materials`, `unreadyMaterials` | Readiness of the authored GPU renderer materials sampled on the game thread. Pending materials can outlive a successful compute compile. Runtime material bindings need a live capture. |
| `frame` | Always `NotRun` in this compile report. Use [visual regression](visual-regression.md) for rendered frames and motion. |

Niagara's asynchronous compiler can request a map before applying rapid-iteration parameters,
then compute the installed script ID after applying them. When a complete, error-free map
has a different ID but the shader resource matches the installed VM, DreamFX requests one
more compile for the affected scripts. It keeps the first comparison and runs the full
checks again. The separate diagnostic retry for a failed map can only supply error text.

`Passed` and `Failed` are observations. `NotRun`, `NotApplicable`, `Unavailable`, `Pending`
and `TimedOut` preserve why a pass could not be established. The strict wait polls outstanding
work on the game thread for up to 120 seconds by default. This is a cooperative budget for
each wait. A single engine callback may exceed it. No shader workers are terminated.

## Running the S03 regression

Use a dedicated [test host](../../Tools/TestHost/README.md) with the current plugin built.
The script writes a new isolated package under `/Game/DreamFXAutomation/S03_<id>` and keeps
the per-attempt sources and logs under `Saved/DreamFX/S03/<id>`.

```powershell
pwsh -NoProfile -File Plugins/DreamFX/Tests/Tools/Test-GpuValidation.ps1 -Project ./DreamFXTestHost.uproject -Engine <EngineRoot>
```

The script builds a copy of the GPU smoke sample on D3D12. It checks an unchanged build
without `-Force`, injects an unknown HLSL function into the particle velocity input twice,
then replaces it with another invalid function and checks the diagnostic count and symbol.
It revisits the first input with warm caches at the same script path and rejects diagnostics
from the other input. Every invalid function must fail in the shader layer with a passing VM
and translation. Each refusal
must leave the last successful package hash and write time unchanged. A repaired build must
pass again. Separate cases cover strict and ordinary NullRHI, CPU-only and disabled GPU
emitters. The script ends with `S03: OK` only after all checks complete.

`DreamFX.Regression.Compile.GpuValidation` complements these separate processes. It works
on a transient Niagara system, replaces diagnostics on the same shader resource, exercises
an expired wait budget, removes and restores translation data and disables the emitter.
Injected diagnostics test reporting and comparison. Only the D3D12 script exercises the
actual failing GPU compiler jobs.
