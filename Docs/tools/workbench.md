# DreamFX Workbench

Open **Tools ▸ DreamFX Workbench**. To start with an existing Niagara System, right-click it in the
Content Browser and choose **DreamFX ▸ Preview in DreamFX Workbench**. The Niagara system editor has
the same entry under **DreamFX**. These menus require the interactive editor integration.

## Create a project effect

Select a template on the left, give the new system a name, and click **Create + preview**. Use up to
64 ASCII letters, digits or underscores, starting with a letter. For example, `NS_Hit01` creates
`Effects/NS_Hit01.dfs` in the project's [source directory](../getting-started/project-layout.md) and
builds `/Game/Effects/NS_Hit01`. The status line shows the source path. **Open .dfs** opens it.

| Template | Motion | First controls to try |
| --- | --- | --- |
| Cinder burst | Sparks with individual launch directions and a ballistic arc | Count, Speed, Gravity |
| Tidal ring | A spreading wave with a rotating ripple | Radius, Twist, Lifetime |
| Orbital helix | Two continuous strands winding around the vertical axis | Rate, Turns, Height |

Each template is one standalone CPU system. Share the new source with your team. Changes to the
originals under `Resources/Workbench/` have no effect on copies. The workbench refuses a name if
the destination file, a loaded or saved package, or another parsed source claiming that path already
exists. If generation fails after creation, the source stays on disk for correction.

## Check motion in isolation

The asset picker loads a private copy of a system into an editor preview world. The normal viewport
camera controls work here. **Frame** centers the current effect bounds. **Grid** toggles the floor
grid. **Bounds + stats** shows bounds, simulated age and per-emitter counts. GPU counts are estimates.

**Replay** restarts playback. **Pause** holds the desired age. Drag the timeline to seek and pause
or use **+1 frame** to advance the target by 1/60 s. The timeline loops at eight seconds or when the
system completes. A system with its own fixed simulation step may reach a slightly different age.
A long seek can take several frames. Nondeterministic effects can vary when replayed.

The right panel reads Niagara's exposed `User.*` defaults, including those of imported systems.
Float, integer, boolean, Vector2, Vector, Vector4 and linear Color parameters are editable. Color
channels are RGBA and allow HDR values. Other parameter types are listed read-only. Changing a
value re-simulates the preview, including spawn-only inputs. **Reset** restores one control and
**Reset all** discards all preview changes. **Reload** replaces the snapshot with the current asset.

## Apply defaults to a project source

Choose **Apply to .dfs...** to review changed components and confirm. This action requires a generated
system with a current project source. It replaces only the literal components that changed. A default
inherited from another source, an expression or a differing asset default blocks the whole save.
Reset that control to apply the remaining ones. A dirty asset, changed source bytes, stale dependency,
missing baseline or mismatched asset facts also block the write. Resolve the edits and reload.

The previous file is backed up under `Saved/DreamFX/Workbench/`. The workbench then queues a normal
[source rebuild](incremental-builds.md). Wait for its result and **Reload** to see the built defaults.
The backup remains if the build fails. As with other rebuilds, despawn any live level instances first.
The preview itself uses a transient copy. The editor checks on-disk changes and cannot detect unsaved
text in an external editor.

## Verify in a test host

The `DreamFX.Workbench.Parameters` and `DreamFX.Workbench.Templates` automation tests check literal
edits and compile every expanded template without saving packages. A separate rendered test creates
unique project effects and leaves the sources, assets, backup and screenshots in the
[test host](../../Tools/TestHost/README.md). Close its editor, then run the following in PowerShell.

```powershell
& "<EngineDir>/Engine/Binaries/Win64/UnrealEditor-Cmd.exe" "<HostDir>/DreamFXTestHost.uproject" -unattended -nosplash -RenderOffscreen -DreamFXWorkbenchCapture "-ExecCmds=Automation RunTests DreamFX.Workbench.Interaction" "-TestExit=Automation Test Queue Empty"
```

The rendered test needs a real RHI. The opt-in flag and the `DreamFXTestHost` project name are
both required to exercise the editor controls. Check the log for three capture paths and inspect
the PNG files under `Saved/DreamFX/Workbench/`.
