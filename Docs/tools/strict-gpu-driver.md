# Strict GPU builds

Close the project, rebuild the editor module and use a Windows D3D12 worker.
From the project directory, run the bundled sample.

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 build Plugins/DreamFX/DreamSource/FX/Samples/NS_DreamFXGpuSmoke.dfs -StrictGpu
```

The driver starts `DreamFXStrictGpuBuild` with one absolute `-File`, `-StrictGpu`,
`-AllowCommandletRendering`, `-RenderOffscreen` and `-d3d12`. It requires a matching commandlet
completion and a final `DreamFXValidation` report confirming strict D3D12 success and a passing
ShaderMap. A stale plugin cannot fall back to the ordinary build. Missing evidence, an unavailable
backend or no enabled GPU emitter fails the check. The ordinary build keeps its Null RHI path.

Only `-Force`, `-NoSave`, `-Raw`, `-Project` and `-Engine` can accompany this switch.
Use `-NoSave` for an in-memory check. `-Force` bypasses freshness only.
Stop at [DFX8018](build-safety.md) and review the affected values before taking any further action.
Check [rendered frames](visual-regression.md) separately.

## CI

Run the standard gate and the additional GPU failure and recovery test on an isolated test host.

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/ci.ps1 -StrictGpu -Project <project.uproject> -Engine <engine-root>
```

The job passes the explicit project and engine to `Tests/Tools/Test-GpuValidation.ps1`.
It requires exit zero and the line `S03: OK` before reporting `ci: OK`. The GPU job writes packages,
so `-SkipBuild` and `-CleanNew` are incompatible. Omit `-StrictGpu` to keep the regular headless gate.

The driver checks running Unreal processes just before launch. It refuses the same project
or a process whose project cannot be identified. Use a regular `.uproject` descriptor. Project
directories reached through junctions are compared by their resolved paths. Keep the host reserved
for the full run.
`Tests/Tools/Test-DriverModes.ps1` checks argument routing and simulated verdicts without Unreal.
