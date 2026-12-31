# Astral Iris · 星鸢

Three one-shot Niagara systems share an eight-petal crest, an ice-blue edge and a warm brass thread. Play them individually or use `NS_IrisCombo` for the whole action. In sequence, the iris locks, two blades cut across the centre, then the crest bursts into glass.

| System | Duration | Suggested still | Materials |
| --- | ---: | ---: | --- |
| `NS_IrisSeal` | 1.60 s | 0.85 s | `M_IrisSeal`, `M_IrisShard` |
| `NS_IrisCross` | 1.00 s | 0.32 s | `M_IrisArc`, `M_IrisShard` |
| `NS_IrisBloom` | 1.40 s | 0.24 s | `M_IrisNova`, `M_IrisShard` |
| `NS_IrisCombo` | 3.10 s | 1.87 s | All four |

## Build from source

Use a separate Unreal Engine 5.8 project with Niagara, DreamFX and DreamShader 2.2 enabled. The sample uses only engine modules and procedural materials. No external textures, meshes or fonts are needed.

### Install and preview

Run this in your demo project root, substituting your project file for `Demo.uproject`.

```powershell
pwsh -NoProfile -File Plugins/DreamFX/Tools/Build-DreamFXSet.ps1 -Project Demo.uproject -Install -Preview -Video -FrameRate 60 -Width 1920 -Height 1080
```

Open the generated gallery's `index.html` to play all four systems. MP4 output requires FFmpeg.
Omit `-Video` for frame viewers and contact sheets only. For subsequent edits, work in the project's `DreamSource/` and omit `-Install` to rebuild those copies.

### Manual build

1. With the editor closed, copy the two folders under `DreamSource/` into the project's `DreamSource/`, preserving `Shader/DreamFXCombat/` and `FX/DreamFXCombat/`. Reserve `/Game/DreamFXCombat/` for the generated assets.
2. Check the four `.dss` files, then compile them. They use the Graph backend so the following headless FX build can load the saved materials. Keep them on disk for that build and for playback.
3. Lint all eight `.dfe` and four `.dfs` files. Build the four systems with `-Force`, then run `verify`. Each system pulls in its emitters by relative path. The `.dfe` files have no separate build product. The generated systems and materials share the same names as the sources, under `/Game/DreamFXCombat/`.

## Staging

Use a stationary 16:9 camera with a 45° horizontal field of view and a dark background. Aim at the effect origin from 720 cm away, looking down 10° along the negative X axis. With the component at the origin, the camera is approximately at `(709, 0, 125)` with rotation `Pitch=-10, Yaw=180, Roll=0`. Lock exposure. Start with restrained bloom to preserve the dark gaps between facets.

Start `NS_IrisCombo` once. Its emitter stacks trigger Seal at 0 s, Cross at 1.31 s and Bloom at 1.63 s. Hold through 3.1 s for the last sparks. To retime the combo, edit the `SpawnTime` values in this system only, extending `LoopDuration` beyond the last spawn if necessary. A particle's normalized age drives its shader, so these timings are relative to activation.

The large sprites face the camera. The depth and parallax come from the smaller particles. The silhouette is designed for a front view. Move the component off the floor so the lower arc stays visible.

## Controls

The systems expose the following Niagara user parameters. Set them before activation. The combo exposes all groups. Each individual system exposes Style and its own group.

| Group | User parameter | Default | Effect |
| --- | --- | --- | --- |
| Style | `Scale` | 1 | Scales the silhouettes and throw distances. Use 0.5–1.5 with the supplied bounds. |
| Style | `Intensity` | 1 | Multiplies emissive RGB for all layers. |
| Seal | `MoteCount` | 42 | Motes spiralling towards the centre. |
| Seal | `MoteTint` | (2.95, 0.78, 0.145, 1) | Linear HDR colour of the motes. |
| Cross | `CutAngle` | 21° | The return cut uses 176° minus this angle. |
| Cross | `SparkCount` | 56 | Sparks aligned with their direction of flight. |
| Cross | `SparkTint` | (3.21, 0.71, 0.084, 1) | Warm end of the spark gradient. |
| Bloom | `GlassCount` | 68 | Larger shards with spin, gravity and drag. |
| Bloom | `GlassTint` | (2.16, 0.62, 0.065, 1) | Warm end of the glass gradient. |

Set any count to zero to see the corresponding main silhouette alone. Tint alpha controls the opacity of the entire particle group. Each material also exposes `Radiance` (default 1, slider 0–3). The two sabre emitters use particle alpha internally to select the ice or fire palette in `M_IrisArc`.

Edit a shared `.dfe` to change both an individual effect and its counterpart in the combo. Rebuild both systems after the edit. The Niagara assets contain copies of the emitters. All systems and emitters use fixed random seeds and CPU simulation. Gravity and drag are integrated per step, so match the simulation step when comparing captures.
