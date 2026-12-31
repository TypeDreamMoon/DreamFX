# Authoring a material and an effect together

DreamFX can build a named set of DreamShader materials followed by the Niagara systems that use
them. This integration is optional. The DreamFX editor module has no DreamShader dependency.

Start with a closed UE 5.8 test project containing built **DreamShader and DreamFX project plugins**
and their source drivers. The set driver expects the standard project roots `DreamSource/Shader` and
`DreamSource/FX`. Keep a legacy project on its current layout until it has been deliberately migrated.

## Try the Astral Iris set

From the project directory, use the first command for a read-only preflight and the second to install
the sources, check them, compile four materials and render the three individual systems and their combined sequence.

```powershell
$set = 'Plugins/DreamFX/Tools/Build-DreamFXSet.ps1'
& $set -Project ./MyGame.uproject -Install -PlanOnly
& $set -Project ./MyGame.uproject -Install -Preview
```

An installation refuses existing sources and destination packages. All paths are checked before the
first copy. Correct any errors in the **project** sources after installation and run without `-Install`.
Each step stops at the first driver error. Previously completed steps are retained. The generated
materials need to stay on disk for Niagara to resolve them in the next process.

```powershell
& $set -Project ./MyGame.uproject -CheckOnly
& $set -Project ./MyGame.uproject -Preview -Video -Width 1920 -Height 1080 -FrameRate 60
```

A regular run builds only the named set. It overwrites its generated packages from the project
sources. Preserve intentional asset edits first. The driver never authorizes a lossy Niagara save.
`-CheckOnly` runs shader front-end checks and FX lint. Real shader and rendering failures require the
build and preview. Reports are under a fresh directory in `Saved/DreamFX/Sets` or the given `-Out`
directory. Open its `index.html` to review the systems together. `-Video` requires FFmpeg and adds
a looping H.264 player. A capture set can also be indexed independently with
`Tools/Visual/New-DreamFXGallery.ps1 -Set <manifest> -Captures <directory>` in the plugin folder.
See [visual regression](visual-regression.md) for preview dependencies.

## Use another set

`-Set` selects a trusted JSON file. Its sibling `DreamSource` directory supplies the files at install
time. Version 1 accepts a folder relative to the Game mount, an ordered list of materials, optional
`emitters` and an ordered list of systems. Emitters are shared `.dfe` sources beside the systems.
They are checked separately and generate no individual assets. Keep one exported material per file and the asset names aligned with the
filenames. This deliberately small format leaves the rest of the project alone.

```json
{
  "version": 1,
  "folder": "VFX/Blade",
  "materials": ["M_Stroke"],
  "systems": [{"name": "NS_Slash", "frames": 30, "distance": 600}]
}
```

In this example the shader is `DreamSource/Shader/VFX/Blade/M_Stroke.dss` and exports
`void M_Stroke(inout material m)`. The FX file is `DreamSource/FX/VFX/Blade/NS_Slash.dfs`, with the
header `System(Name="VFX/Blade/NS_Slash", Root="Game")` and a material reference to
`/Game/VFX/Blade/M_Stroke`. The system's `frames` field specifies duration in 30 Hz frames.
`-FrameRate` changes simulation and capture frequency while keeping this duration to the nearest
frame. The camera distance is in centimetres. Optional `title`, per-system `label` and `poster`
(time in seconds) control the gallery. Use `-Engine` to select the engine root when a test host uses a different engine association.
