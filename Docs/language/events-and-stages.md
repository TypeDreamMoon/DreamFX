---
title: Events and simulation stages
description: OnEvent handlers and named Stage blocks — their identities, declaration order, and why a DataInterface name is the whole contract.
---

Beyond the six fixed stacks, an emitter may carry several **event handlers** and any number of
**simulation stages**. Both are ordinary stacks: module calls, folded assignments, `disabled`, all of
it.

## `OnEvent` — reacting to another emitter's events

```cpp
Emitter Receiver
{
    ParticleSpawn = { … }

    OnEvent(Source = Sparks, Event = "LocationEvent", Mode = SpawnedParticles, SpawnNumber = 2) = {
        ReceiveLocationEvent();        // ordinary stack statements; runs per received event
    }
}
```

The header configures the handler; the block is a stack like any other.

| Argument | Meaning |
| --- | --- |
| `Source` | the emitter in this system that generates the event. **Required** |
| `Event` | the event it generates (a `GenerateLocationEvent()` module sends `"LocationEvent"`). **Required** |
| `Mode` | `SpawnedParticles` spawns `SpawnNumber` new particles per event and runs the block on them; `EveryParticle` runs it on the existing ones |
| `SpawnNumber` / `RandomSpawnNumber` / `MinSpawnNumber` | how many to spawn |
| `MaxEventsPerFrame` | the per-frame ceiling on events handled |
| `UpdateAttributeInitialValues` | whether initial values are updated |

Write only the ones that differ from the defaults. A missing `Source` or `Event`, or an unknown
argument, is [DFX2025](../diagnostics/DFX2xxx.md#dfx2025).

Exports can also use backquoted source tokens: `` `<none>` `` for a handler reading from its own
emitter, or `` `<unresolved GUID>` `` for a stale source identifier. Both rebuild verbatim; an
unresolved source reports `DFX5036` because the handler never fires. See the
[system reference](dfs.md) for the full event-source contract.

### Distinguishing handlers

Use a distinct `Id` for **each** handler when an emitter declares several. A single handler can
omit `Id` for compatibility. Use an identifier such as `Id = Front` or `Id = Back`. Aliases are
case-insensitive and scoped to the receiving emitter. Exports use the equivalent quoted 32-digit
Niagara script usage GUID. Keep the id with the block when moving it or changing its source.
A duplicate id, or mixing named and unnamed handlers, fails with `DFX5200`.

A `from` or `Parent` override that declares any event handlers replaces the complete group in
declaration order. Omitting all of them keeps the inherited group. The same rule applies to
native `inherits`.

Before a write, DreamFX checks every existing event group, including receivers that would
be removed or reset by `inherits`. A matching id in the current source or in the previous
build of that same source identifies an owned handler. An inherited event must match the
actual parent version and its last merged snapshot. Naming a new parent cannot claim an
unrelated event on the existing emitter.

`DFX5203` blocks an unclaimed handler, including an unclaimed zero id. Review the original
source and export the whole system. For a legacy singleton without an id, the same event
name and source must identify it on first adoption. A mixed group uses the exported id
for the zero member. Previously built single-handler sources keep their existing ownership.
A forced build still checks ownership and the save gate.

An event *generator* usually needs `RequiresPersistentIDs = true` in the source emitter's `Settings`,
because it reads `Particles.ID`; without it the build reports the engine's own stack issue
([DFX6003](../diagnostics/DFX6xxx.md#dfx6003)).

## `Stage` — simulation stages

```cpp
Emitter Fluid
{
    Settings = { SimTarget = GPU; }

    ParticleUpdate = { … }

    Stage Settle = {                     // a bare stage: enabled, particle iteration, runs once
        ScaleColor();
    }

    Stage Project(DataInterface = "Emitter.PressureGrid", NumIterations = 10) = {
        …                                // ordinary stack statements; runs per grid cell, ten times
    }
}
```

A stage is a particle stack that runs **after** `ParticleUpdate`, on a GPU emitter
(`SimTarget = GPU`; a CPU emitter with a `Stage` block is
[DFX5033](../diagnostics/DFX5xxx.md#dfx5033)). **Declaration order is run order.**
Moving entire stages without changing their configuration or body lets an incremental build move
the existing stages. The check includes static switches, disabled modules, script versions and
input values. A missing or ambiguous live script or graph output disqualifies that shortcut.
Native children return to the parent baseline before applying stage overrides.

A failed stack write or invalid stage setting releases the temporary edit id on both the script
and its output. Correct the source and rebuild the same system. `DreamFX.Reorder.StageRecovery`
checks an aborted write and an invalid second stage followed by a successful retry. Releasing
the id does not roll back earlier in-memory edits.

| Header argument | Meaning |
| --- | --- |
| `DataInterface` | the grid the stage iterates over (one thread per cell rather than per particle); it already implies the iteration source |
| `Iteration` | the iteration source stated explicitly — `Particles`, `DataInterface`, `DirectSet` — for the shapes that need it, such as a data-interface iteration with nothing bound |
| `NumIterations` | repeats the stage (default 1) |
| `Enabled` | `false` parks it |
| `ExecuteBehavior` | when it runs (e.g. `Always`, `OnSimulationReset`) |

These are the common header fields. Generic stages additionally support direct-dispatch sizing,
thread-count overrides and particle-iteration state filters; the complete argument table is in
the [system reference](dfs.md).

Write only what differs from a freshly added stage. An unknown or misshapen argument is
[DFX2026](../diagnostics/DFX2xxx.md#dfx2026); two `Stage` blocks with one name is
[DFX5032](../diagnostics/DFX5xxx.md#dfx5032) — stages are identified by name, and the build would
otherwise quietly keep whichever stack ran last.

### `DataInterface` is a name, and the name is the whole contract

The engine resolves the iteration grid **by name** at compile time and **never reads the binding's
stored type**. That is not a guess: authored assets ship with type handles that resolve to garbage in
later sessions, and simulate fine.

The grid itself is usually materialized by a module's internal writes — it does not need to be a
declared parameter for the binding to work, and a misspelt name surfaces as the stage compiling
against a grid that does not exist.

### `NumIterations` and `Enabled` take a value **or** a parameter

The value position decides which: a number, `true` or `false` is the literal, and anything that reads
as a name is a binding.

```cpp
Stage Project(NumIterations = 6, NumIterations = Emitter.OVERRIDE.SolveIterations) = { … }
Stage DebugSlice(Enabled = Grid3D_GAS_CONTROLS_SPAWN.RenderDebugSlice) = { … }
```

Both may appear at once, as above, because the engine stores both: the number is the fallback the
binding overrides.

> **Warning:**
>
> That is worth writing rather than simplifying away. A stage whose `Enabled` is bound runs when the
> effect says so, and a rebuild that kept only the literal flag ran it **always** — which is how
> Ninja's debug slice came to draw over the fluid in every mirror.

## Gaps

**[DFX8016](../diagnostics/DFX8xxx.md#dfx8016):** A stage of a custom C++ stage class — anything that is not the engine's generic stage — has no
DreamFXLang form, and is written into the exported file's header as a gap.

A missing or duplicate script id or an ambiguous output blocks the operation before Niagara
opens its stack views (`DFX5204`). Repair the event group in Niagara before retrying.

**[DFX8015](../diagnostics/DFX8xxx.md#dfx8015)** marks an unreadable event stack or a
standalone emitter export with no source context.
Export the owning system to preserve the connections. An empty event stack still carries its
configuration and is exported. If a native group combines a zero id with numbered siblings, the
export assigns the zero member the first free positive id on a temporary copy.

Both belong to the "declared, never dropped" contract — see
[round trip and equivalence](../generation/roundtrip.md).

## Verification

The [multi-handler fixture](../../Tests/Corpus/RoundTrip/EventHandlerPair.dfs) declares the
receiver first. Both stacks consume LocationEvent with different spawn counts and velocity
scales. Asset facts include the native configuration and separate rapid iteration and compiled
facts by script order. `DreamFX.Events.Pair` checks the assets, editing and failure recovery.
Run `DreamFX.Events.PairRuntime` on a rendering RHI for the actual CPU simulation.
Unreal 5.8 refuses Niagara activation with `-NullRHI` even for CPU scripts. Each measurement
activates a solo `UNiagaraComponent` in a private preview world and advances it at 60 Hz.
The receiver has no independent spawner. The test expects the first
batch of three events to spawn nine particles, then twelve after changing and reordering the
second handler, then three after removing it. `DreamFX.Incremental.Equivalence.Relay` adds
saved-package reloads and compares incremental writes to full builds. `DreamFX.Events.Routes`
covers the self token, two emitters raising the same event, a renamed source, a disabled module
and the standalone export gap. Disabling a module only skips that call. A handler configured
to spawn particles can still spawn them even when its module is disabled.

During event and stage probes DreamFX temporarily disables Niagara's usage-ID
traversal cache. It removes its own tagged override on exit. A higher, explicit
console priority is restored only if the temporary value is still present.
`DreamFX.Reorder.TraversalScope` checks nested scopes, the live Niagara setting
and the priority that remains after the operation.

Run `DreamFX.Reorder.StageShaderMap` with a graphics RHI on UE 5.8 or later.
It builds the [two-stage fixture](../../Tests/Corpus/RoundTrip/SimulationStage.dfs)
in memory. The compiler emits its built-in particle dispatch followed by Settle.
Enabling Sharpen and moving it first puts its four iterations ahead of Settle.
Restoring the order and disabling Sharpen removes it from the compiled list.
Each step checks the live compute ShaderMap, script identity, native usage IDs and
compiled metadata. This test covers the dispatch plan. Check the rendered result
separately for effects that depend on the simulated output.
