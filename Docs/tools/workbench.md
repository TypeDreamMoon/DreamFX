# DreamFX Workbench

Open **Tools ▸ DreamFX Workbench**. To start with an existing Niagara System, right-click it in the
Content Browser and choose **DreamFX ▸ Preview in DreamFX Workbench**. The Niagara system editor has
the same entry under **DreamFX**. These menus require the interactive editor integration.

The window follows the Unreal Editor theme. Use the globe in the header to switch just the workbench
between English and Chinese for the current editor session. The Tools menu and review windows follow
the editor language. The artwork on a template card illustrates its motion. The center viewport runs
the actual Niagara system.

## Create a project effect

Opening the workbench without an asset starts a private Cinder preview. Select any template on the
left and adjust its parameters on the right. Previewing a template creates neither a project source
nor a saved package. You can change the suggested name. **Create system** saves the current values as
defaults in both the new source and the generated Niagara system. Use up to
64 ASCII letters, digits or underscores, starting with a letter. For example, `NS_Hit01` creates
`Effects/NS_Hit01.dfs` in the project's [source directory](../getting-started/project-layout.md) and
builds `/Game/Effects/NS_Hit01`. The status line shows the source path. **Open source** opens it.

| Template | Motion | First controls to try |
| --- | --- | --- |
| Cinder burst | Sparks with tapered streaks that follow the flight path | Count, Speed, Gravity |
| Tidal ring | A moving crest, a trailing wave and suspended spray | Radius, Twist, Lifetime |
| Orbital helix | Two rotating streams with fine filaments and drifting sparks | Rate, Turns, Height |

Each template is one standalone CPU system. Share the new source with your team. Changes to the
originals under `Resources/Workbench/` have no effect on copies. The workbench refuses a name if
the destination file, a loaded or saved package, or another parsed source claiming that path already
exists. If generation fails after creation, the source stays on disk for correction.

## Check motion in isolation

The asset picker loads a private copy of a system into an editor preview world. The normal viewport
camera controls work here. Choose **Perspective**, **Front** or **Top** and the **Studio**, **Black**
or **Slate** background. The camera fits the opening motion. The frame button centers the current
bounds. Toggle the floor grid or bounds and statistics when needed. While inspecting, hover over the
emitter count for simulated age and per-emitter counts. GPU counts are estimates. Use the focus
button to hide both side panels, or collapse only the library from the header.

Drag the ruler to seek and pause. Space toggles playback and the arrows step by 1/60 s when the
timeline has focus. Home and End move to the ends of the ruler. The speed menu covers 0.25× to 2×.
The restart button returns to zero and plays. Templates and newly created systems show three 1.3 s
cycles. Loading a project asset uses its positive Niagara editor playback end, falling back to eight
seconds. Playback also restarts when a system completes. This does not edit the Niagara timeline.
A fixed simulation step can produce a slightly different age. Long seeks can take several frames.
Nondeterministic systems can vary when replayed. If the editor reduces background rendering, the
workbench requests a short redraw for interactions and another when a paused seek finishes. This
leaves the editor's background CPU setting unchanged.

The right panel reads Niagara's exposed `User.*` defaults, including those of imported systems.
Float, integer, boolean, Vector2, Vector, Vector4 and linear Color parameters are editable. Color
channels are RGBA and allow HDR values. Click the swatch to open the color picker. Search by name
or type and click **Edited** to see only modified rows. A source can supply group headings and
parameter descriptions. Other parameter types are listed read-only. Changing a
value re-simulates the preview, including spawn-only inputs. **Reset** restores one control and
**Reset all** discards all preview changes. **Reload** replaces the snapshot with the current asset.

## Apply defaults to a project source

Choose **Apply to source** to review changed components and confirm. This action requires a generated
system with a current project source. It replaces only the literal components that changed. A default
inherited from another source, an expression or a differing asset default blocks the whole save.
Reset that control to apply the remaining ones. A dirty asset, changed source bytes, stale dependency,
missing baseline or mismatched asset facts also block the write. Resolve the edits and reload.

The previous file is backed up under `Saved/DreamFX/Workbench/`. The workbench runs a
[protected rebuild](build-safety.md) of the reviewed source and waits for its result. Other pending
files keep their normal watcher policy. **Reload** after a successful save to see the built defaults.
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
both required to exercise the editor controls. Check the log for six capture paths under `Saved/DreamFX/Workbench/`. For each template,
inspect the paused `Draft_` image and the image of the created system with bounds enabled. The test
checks the actual Niagara age and reads back bright chromatic pixels from the viewport. A stale or
empty viewport can fail even if the ruler has moved. The test also toggles languages, filters
parameters, checks focus mode and verifies the default in the created asset and its parsed source.
