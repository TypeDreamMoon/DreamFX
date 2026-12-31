<p align="center">
  <img alt="DreamFX banner" src="./Images/banner.png" />
</p>

<table>
  <tr>
    <td width="64%" valign="top">
      <h1>DreamFX</h1>
      <p><strong>Text-first Unreal Engine Niagara authoring with DreamFXLang.</strong></p>
      <p>
        DreamFX compiles <code>.dfs</code>, <code>.dfe</code> and <code>.dfm</code> source files into standard
        <code>UNiagaraSystem</code>, <code>UNiagaraEmitter</code> and <code>UNiagaraScript</code> assets — and
        can export existing Niagara systems back to source. Keep the source and review any edits made to
        generated assets before rebuilding.
      </p>
      <p>
        <img alt="Unreal Engine 5.8" src="https://img.shields.io/badge/Unreal%20Engine-5.8-313131" />
        <img alt="Version 1.0.0" src="https://img.shields.io/badge/version-1.0.0-blue" />
        <img alt="Works on stock engine" src="https://img.shields.io/badge/installed%20engine-supported-green" />
      </p>
      <p>
        <a href="README.zh-CN.md">中文文档</a> &nbsp;·&nbsp;
        <a href="Docs/getting-started/quickstart.md">Getting started</a> &nbsp;·&nbsp;
        <a href="Docs/language/README.md">Language reference</a> &nbsp;·&nbsp;
        <a href="Docs/diagnostics/README.md">Diagnostics</a> &nbsp;·&nbsp;
        <a href="Docs/tools/editor-integration.md">Editor tools</a> &nbsp;·&nbsp;
        <a href=".skill/">AI skills</a> &nbsp;·&nbsp;
        <a href="CHANGELOG.md">Changelog</a>
      </p>
      <p>
        <a href="https://github.com/TypeDreamMoon/DreamFX/issues">
          <img alt="Issues" src="https://img.shields.io/github/issues/TypeDreamMoon/DreamFX" />
        </a>
        <a href=".skill/">
          <img alt="Agent skills" src="https://img.shields.io/badge/Agent%20skills-5-8A2BE2" />
        </a>
        <a href="https://github.com/TypeDreamMoon/DreamShader">
          <img alt="Sister project DreamShader" src="https://img.shields.io/badge/sister%20project-DreamShader-181717" />
        </a>
      </p>
    </td>
    <td width="36%" align="center" valign="middle">
      <img src="./Images/character.png" width="260" alt="DreamFX character" />
    </td>
  </tr>
</table>

> [!TIP]
> Keep every `.dfs`, `.dfe` and `.dfm` in version control. A source can only recover what it describes.
> Use [Write Back to Source](Docs/tools/pull.md) to review changes and keep backups for editor-only data.

## Make, review and render an effect

- **Create** one of three templates in [Tools ▸ DreamFX Workbench](Docs/tools/workbench.md).
  Tune a private copy, replay the motion and review changes before applying them to the project.
- **Render** a saved system with [preview](Docs/tools/visual-regression.md), or add `-Preview` to a
  single-system build. Inspect the keyframes, replay controls and per-frame visual differences.
- **Try [Astral Iris](Examples/Combat/README.md)** in a separate project with DreamShader.
  The [set driver](Docs/tools/shader-sets.md) builds the materials, three attacks and complete sequence.

> [!IMPORTANT]
> Rebuild the editor module when upgrading. `-Force` only bypasses the freshness check.
> Read [DFX8018](Docs/tools/build-safety.md) before approving any loss. The driver requires a
> matching build entry point. Approved replacements have a [package recovery tool](Docs/tools/recovery.md).

---

## What it looks like

```cpp
System(Name="Effects/NS_Hello", Root="Game")
{
    Properties = {
        float Speed = 150.0 [ Group="Motion" ];   // exposed as User.Speed
    }

    Emitter Motes
    {
        Settings = {
            SimTarget = CPU;  Determinism = true;  RandomSeed = 1;
            AllocationMode = Fixed;  PreAllocationCount = 64;
        }

        EmitterUpdate = {
            EmitterState(LifeCycleMode = Self, LoopBehavior = Infinite);
            SpawnRate(SpawnRate = 20.0);
        }

        ParticleSpawn = {
            Spawn/Initialization/V2/InitializeParticle(
                LifetimeMode = DirectSet, Lifetime = 2.0,
                SpriteSizeMode = Uniform, UniformSpriteSize = 8.0
            );
            SystemLocation();
            AddVelocityInCone(ConeAngle = 30.0, VelocityStrength = User.Speed);
        }

        ParticleUpdate = {
            ParticleState();
            GravityForce(Gravity = (0, 0, -400));
            SolveForcesAndVelocity();
        }

        SpriteRenderer Core
        {
            Alignment = Unaligned;  FacingMode = FaceCamera;  SortMode = ViewDepth;
        }
    }
}
```

```bash
pwsh -File Plugins/DreamFX/.skill/dfx.ps1 build DreamSource/FX/Effects/NS_Hello.dfs
```

No editor required — generation runs headless. With the editor open, saving the file rebuilds the
asset live (file watcher), so a Niagara preview window doubles as a hot-reloading text workflow. A save
writes only what changed since the last build — a one-value edit on a 1230-line system takes about a
second instead of 17 s (56 s on the stock prebuilt engine) — and falls back to a full rebuild by itself when it cannot trust the asset
([incremental builds](Docs/tools/incremental-builds.md)).

The language covers the full authoring surface: user parameters (including **data-interface
parameters with their configuration**), all six system/emitter stacks, **event handlers**
(`OnEvent(...)`), **named simulation stages** (iteration source, bindings, `ExecuteBehavior`,
`NumIterations`/`Enabled` as value *or* driving parameter), renderers with schema-driven properties
and `Bind`, static switches in every value form, nested dynamic inputs, `hlsl { }` blocks and
`curve { }` literals with tangent modes.

## Quick start

```bash
# 1. sanity check: can the driver reach the engine?
pwsh -File Plugins/DreamFX/.skill/dfx.ps1 list

# 2. build one file / verify without writing / lint only
pwsh -File Plugins/DreamFX/.skill/dfx.ps1 build  DreamSource/FX/Effects/NS_Hello.dfs
pwsh -File Plugins/DreamFX/.skill/dfx.ps1 verify DreamSource/FX/Effects/NS_Hello.dfs
pwsh -File Plugins/DreamFX/.skill/dfx.ps1 lint   DreamSource/FX/Effects/NS_Hello.dfs

# 3. bring an existing Niagara system into text
pwsh -File Plugins/DreamFX/.skill/dfx.ps1 decompile /Game/VFX/NS_Explosion

# 4. the whole tree, CI-style
pwsh -File Plugins/DreamFX/.skill/ci.ps1
```

Fifteen-minute walkthrough: [Docs/getting-started/quickstart.md](Docs/getting-started/quickstart.md).

## What it generates

| File | Declares | Produces |
| :-- | :-- | :-- |
| `.dfs` | `System` | a `UNiagaraSystem` |
| `.dfe` | `Emitter` | nothing on its own — merged into a `.dfs` by `from` |
| `.dfm` | `Module` / `DynamicInput` | a `UNiagaraScript` (works on the installed engine through a reflection backend) |

## Round-trip, verified four ways

Decompilation is not a convenience export — it is a contract. Anything the language cannot express
is written into the file header as an explicit gap, never dropped silently, and `Adopt` refuses to
take over an asset unless the re-export matches byte for byte.

| Layer | Question it answers |
| :-- | :-- |
| **L1** `mirror-diff` | does the mirror's export match the original's, line by line? |
| **L2** | does the mirror compile clean? |
| **L3** | does the rebuilt system *simulate* like the original? (fixed-step SimCache, per-frame particle counts, self-control for nondeterministic content) |
| **asset-diff** | do the two assets agree *as assets* — reflection-walked facts including the compiler's own view, independent of the exporter? |

The 55-case corpus additionally compares "the asset built from a fixture" against "the asset rebuilt
from its export", so a loss that is symmetric on both sides of the text comparison still shows.
Exports land in a `Decompiled/<original path>` namespace: the whole tree is first-class source that
rebuilds into mirrors and structurally cannot touch the originals.

One more thing: the same source tree builds with **zero `#if` engine forks** on a customized source
build and on the stock installed engine.

## Documentation

Start with the [complete documentation index](Docs/README.md). English originals live in this repository;
the documentation site publishes generated English pages and reviewed Chinese translations.

| | |
| :-- | :-- |
| **[Getting started](Docs/getting-started/quickstart.md)** | nothing → running effect, no editor required |
| **[Language reference](Docs/language/README.md)** | `.dfs` / `.dfe` / `.dfm`, values, curves, events, stages |
| **Inheritance** | [System source `Parent`](Docs/language/system-inheritance.md) and [native emitter `inherits`](Docs/language/native-emitter-inheritance.md) |
| **[Diagnostics](Docs/diagnostics/README.md)** | all `DFXnnnn` codes with file/line/column, generated from source and drift-checked |
| **[Editor tools](Docs/tools/editor-integration.md)** | menus, right-click actions, toolbar, VSCode workspace |
| **[Incremental builds](Docs/tools/incremental-builds.md)** | what a save writes, what each edit costs, when it falls back to a full rebuild |
| **[Changelog](CHANGELOG.md)** | what each release covers, and the known-issue list |

## Editor and tooling

| | |
| :-- | :-- |
| **Editor integration** | *Tools* menu, Content Browser right-click (build / decompile / Adopt / export `.dfe`), Niagara editor toolbar, level toolbar — all on the same pipeline, `-NoDreamFXEditor` turns it off |
| **[Native Niagara editing](Docs/tools/native-editing.md)** | Inspect a source or live asset, preview a scoped change and verify a copy. Use the explicit review workflow before saving. |
| **File watcher** | save the source, the asset rebuilds — [incrementally](Docs/tools/incremental-builds.md), writing only the difference; open the generated asset for a live preview |
| **`dfx.ps1`** | `build · native · preview · visual-diff · restore · pull · verify · lint · decompile · decompile-all · mirror-diff · asset-diff · coverage · rename · schema · list · corpus · info` |
| **`ci.ps1`** | lint → build → verify → corpus, one command, editor closed |
| **Provenance stamps** | source hash + generator version + module version GUIDs on every generated asset; `verify` reports edited-by-hand, stale, and version-drifted assets |

## AI support

Five agent skills ship with the plugin under [`.skill/`](.skill/): `dream-fx-create`,
`dream-fx-verify`, `dream-fx-diagnose`, `dream-fx-decompile` and `dream-fx-preview`. The visual
report requires a rendering RHI to capture frames and Python, NumPy and Pillow for analysis.

## Contributing

Bug reports, proposals, docs fixes and pull requests are welcome; start with [CONTRIBUTING.md](CONTRIBUTING.md).
Report bugs through the [issue forms](https://github.com/TypeDreamMoon/DreamFX/issues/new/choose) with the
output of `pwsh -File Plugins/DreamFX/.skill/dfx.ps1 info`; ask questions in
[Discussions](https://github.com/TypeDreamMoon/DreamFX/discussions).
Using a coding agent? Point it at [AGENTS.md](AGENTS.md) first.

## Requirements and boundaries

- **Engine**: Unreal Engine 5.8 (source builds and the installed/stock engine are both supported and
  release-verified). Depends on the engine's Niagara external-edit API (`UNiagaraExternalEditUtilities`,
  marked EXPERIMENTAL engine-side); drift is surfaced by startup self-checks, never absorbed silently.
- **Host projects must enable the same content plugins as the authoring project** (e.g.
  `NiagaraFluids`): an unmounted plugin blinds the module probe, and sources referencing its modules
  surface as explicit gaps or compile errors.
- **Sources live in `DreamSource/FX/`** (*Project Settings ▸ Dream Source ▸ FX*), each plugin's in its
  own `DreamSource/FX/`. A project still on the old `DFX/` keeps working, with a deprecation warning
  and a one-click migration in the editor ([layout and naming](Docs/getting-started/project-layout.md#the-dreamsource-layout)).
- **Close the editor for package-writing commands** (`build`, `corpus`, `mirror-diff`,
  `decompile-all`) — two processes saving the same packages race silently.
- Not covered (by design or not yet): Scratch Pad, module-internal graph lowering, GPU/CPU branch
  conditions, Scalability conditions. Emitter `from` copies source; native asset inheritance uses
  `inherits`, and system source inheritance uses `Parent`. Degradations are
  diagnosed, not silent — see [CHANGELOG](CHANGELOG.md) for the 1.0.0 known-issues list.

Documentation: [English](Docs/README.md) · [简体中文](Docs/zh-CN/README.md) (imported translations awaiting review).
