---
title: Engines and backends
description: Choose a Niagara backend, understand version-specific limits and verify a new engine with the same test inputs.
---

## One source tree for both UE 5.8 builds

UE 5.8 remains the release baseline. Build the same commit on the installed engine
and the source engine. Build rules check which Niagara calls can link. At runtime
DreamFX checks the corresponding types and selects the available graph backend.
Compare both the resulting schema and the independent asset facts.

Use the [capability report](../tools/capabilities.md) for the running editor and
the [evidence matrix](../tools/native-baseline.md) for actual test results. Capture
the commit, engine changelist and enabled plugins separately for each host.

## Three outcomes for `.dfm`

Writing HLSL onto a Niagara custom node needs `UNiagaraNodeCustomHlsl::SetCustomHlsl`, and building
the graph around it needs four more declarations. MoonEngine puts an export macro on all five; a
stock engine exports none of them.

But *exported* and *reachable* are not the same thing — public data members need no export macro,
public virtuals dispatch through the vtable, and a private field that is a `UPROPERTY` can be written
by name. Hence:

| Backend | When | Behaviour |
| --- | --- | --- |
| **direct** | the engine exports the five declarations | calls them; this is MoonEngine |
| **reflection** | it does not, but the shapes it depends on all check out | rebuilds each operation from the public surface |
| **degraded** | a shape it depends on has moved | **refuses to generate**, and says which one |

The reflection backend is **verified against the direct one** rather than assumed equivalent: the
same `.dfm` built both ways reads back with a byte-identical schema, and that holds across engines.

```bash
# force the reflection backend on an engine that does not need it —
# this is how the two paths are diffed on one machine
pwsh -File Plugins/DreamFX/.skill/dfx.ps1 build DreamSource/FX/Modules/ToonSpin.dfm -ForceReflectionBackend
```

> **Note:**
>
> **The product was never the limited part.** A generated module is an ordinary `UNiagaraScript`: any
> engine loads it, references it, cooks it and runs it. *Generate anywhere it works, commit the
> asset, everyone consumes it.*

When neither backend can run:

| Situation | Outcome |
| --- | --- |
| asset committed and matching the source | build skips it, CI stays green |
| source edited without regenerating | [DFX5107](../diagnostics/DFX5xxx.md#dfx5107) |
| no asset at all | [DFX5100](../diagnostics/DFX5xxx.md#dfx5100), naming the check that failed |

## An experimental API: drift must surface

DreamFX depends on the engine's Niagara external edit API (`UNiagaraExternalEditUtilities`), which
the engine marks EXPERIMENTAL. **Startup self-checks surface drift; it is never absorbed silently.**

The cost of that choice is that an engine upgrade may require touching DreamFX. The benefit is that
it will not, unnoticed, generate an asset through a degraded path that looks right and is not.

## Host projects must align their content plugins

The module probe needs a baseline. If the authoring project enables a content plugin such as
`NiagaraFluids`, consumers must enable it too; otherwise sources referencing its modules surface as
gaps or compile errors.

**A whole family of unresolvable names sharing one prefix is a mount point that is missing, not a
source that is wrong.** This is an environment requirement, not a defect.

## Older engines (5.6 / 5.7)

UE 5.6 and 5.7 use the experimental `Compat/` adapter. The module reader follows
the input hierarchy, including children revealed by static switches. Renderer
merge IDs and parent versions are engine-owned. Keep them out of generated source.

The Win64 installed 5.6.1 and 5.7.4 probes covered scoped reads, source changes and
undo, the Effect Type reference round trip, private graphs, multiple events,
reordering and standalone parent/consumer reload. The old engines reject native
support-asset creation, batch saves, the Data Channel pair and lightweight writes.
These are targeted editor checks. Full CI and target-platform packaging need
independent runs.

Use version-matched packages. A shared test project can contain 5.8 assets rejected
during older registry scans. Preserve those files, record the affected paths and
verify scratch samples under new names. Never resave a later version's package in
the older editor. If Intel NPU initialization prevents 5.7 startup in an isolated
test host, one local run used `-DisablePlugins=NNEDenoiser,NNERuntimeORT`. This
process-only option excludes both optional features from that run.

## UE 5.9 checks

The 5.9.0 installed build exercised the reflection backend, GPU shader failure
and recovery, a consumer graph, event delivery and the typed channel pair on
D3D12. Conditional platform and scalability records stay read-only when the new
editor API checks the old value of the enabling switch before applying the record.
Use the live inventory to check access per field. The mixed lightweight creator
remains gated to the recognized 5.8 template.

For UE 5.3–5.5, run the [offline installation inventory](../tools/capabilities.md)
before attempting a build. No editor or runtime support is claimed for these versions.

## Release verification snapshot

The 1.0.0 gates (2026-08-13, commit `4e23c55`) on both engines:

| Gate | Moon (source 5.8.1) | stock (installed 5.8.1) |
| --- | --- | --- |
| ci (lint→build→verify→corpus) | OK, 55 verified / corpus 55 | corpus 55/55 (run alone) |
| decompile-all | 45/45 | 24/24 |
| build -All -Force | 55/0/0 | 30/0/0 (twice in a row) |
| mirror-diff | L1 45/45, L2 45/45 | L1 24/24, L2 24/24 |
| asset-diff | 6 same / 39 different (all declared families) | — |
| L3 runtime equivalence | 45 pairs: 7 exact / 0 differ / 38 undecidable | — |
