# Offline native requests

Use `dfx.ps1 native` to inspect saved assets on a closed Windows project. Rebuild the plugin
before use. The driver checks for active Unreal processes and refuses the same project or an
unknown project. Use a regular `.uproject` file. The check resolves directory junctions and treats
descriptors sharing one project directory as the same host. Keep the host reserved until completion.
Use the editor bridge for a live session with unsaved edits.

From the project directory, put the request in a JSON file and choose a fresh result filename
in an existing directory. For example, to inspect the saved GPU smoke sample, put this in
`request.json`.

```json
{"action":"outline","asset":"/DreamFX/Samples/NS_DreamFXGpuSmoke"}
```

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 native request.json -Out result.json
```

Use `-Project` and `-Engine` to select the host explicitly. The driver resolves both JSON paths
against the current directory and starts a single Null RHI commandlet with
`-run=DreamFXNative -RequestFile=<absolute-path> -ResultFile=<absolute-path>`.
A missing entry point fails the request. There is no automatic retry.

For a graphics request, add `-RenderNative`. It replaces Null RHI with D3D12 and enables
offscreen commandlet rendering. It does not authorize saving files or editing assets. Use
an active graphics session on a machine with a supported GPU.

Use [the action guide](native-editing.md) for input fields and result checks. The
[frame comparison](native-observation.md) can save a set of PNG files on a closed host
when both `saveFrames` and `-Apply` are provided.

## Write permission

Each invocation defaults to read-only. Only add `-Apply` for an explicitly authorized write.
It passes `-NativeApply` to the commandlet. The requested operation must still support writing
and satisfy its review and revision checks. Keep [rebuild safety](build-safety.md) in effect.
On a conflict, read again and review the changes before submitting a new request.

## Results

The driver needs a matching commandlet completion record, a successful process verdict and a JSON
object with boolean `ok: true` and a `result` object. Read that file for details. The console prints
the response path and the `error` string on a failed request. A missing or malformed result or
`ok: false` gives a nonzero exit. The original response stays on disk for inspection. Choose a new
path for each subsequent attempt, including after failures. Use `-Raw` for complete engine output.

`Tests/Tools/Test-DriverModes.ps1` covers the driver with a simulated commandlet. It does not
compile or execute Unreal.
