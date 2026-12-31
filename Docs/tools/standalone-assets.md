# Standalone emitters and functions

A `.dfe` is still a source fragment. A normal `Emitter ... from "Fragment.dfe"`
copies its declarations into the system and creates no emitter package.
Use `standaloneCreate` explicitly to create a native asset for sharing. Use
[`inherits`](../language/native-emitter-inheritance.md) in each consumer that
needs a live Niagara parent.

## Create an emitter

Submit a single JSON request to the native action dispatcher. Keep the request
with your project sources if you need to rebuild it. The declaration belongs
to this request. The action does not adopt the asset or register a source watcher.

```json
{
  "action": "standaloneCreate",
  "kind": "Emitter",
  "asset": "/Game/FX/NE_Shared",
  "version": "eedb1a934fb34f009ba72a456626f811",
  "declaration": {
    "dfe": "Emitter(Name=\"Shared\",Root=\"Game\"){Settings={LocalSpace=true; Determinism=true; RandomSeed=71;} ParticleSpawn={float Particles.SharedMarker=2.0;} SpriteRenderer Card {}}"
  }
}
```

- `asset` is a new long package name under `/Game/`. The final segment is
  the native asset name and emitter alias. The inline fragment's `Name` is
  a source label. It never selects another output.
- `version` is a nonzero GUID for the new asset's single exposed version.
  Retain this GUID when rebuilding into a clean host. Changing it invalidates
  consumers pinned to the earlier version.
- For an emitter derived from another native emitter, add `parent` and
  `parentVersion` together to **declaration**. Supply a full object path such
  as `/Game/FX/NE_Base.NE_Base` and its exact version GUID. Save the parent
  first. The whole ancestor chain must be available, clean and merged.
- For module calls, list the exact public script **object paths** in
  `declaration.scripts` once each. Include dynamic inputs and inherited calls
  still present in the resolved graph. Use the ordinary source version pins
  where a particular script revision matters. A missing, unused or duplicate
  entry fails the request. Assignment nodes keep their local generated scripts.
- The fragment is compiled in a new transient system. Handle `Enabled`,
  system `User.*` bindings, events, simulation stages, private Scratch Pads
  and quoted property or argument values are outside this creation path.
  Keep those effects in their owning system. A standalone emitter build
  provides no separate proof of GPU rendering or simulation equivalence.

Use a different `System(Name=...)` for each consumer. These two declarations
share the same native parent while only the second changes local space.

```dfs
System(Name="FX/NS_First",Root="Game")
{
    Emitter Sparks inherits "/Game/FX/NE_Shared.NE_Shared" version "eedb1a934fb34f009ba72a456626f811" {}
}
```

```dfs
System(Name="FX/NS_Second",Root="Game")
{
    Emitter Sparks inherits "/Game/FX/NE_Shared.NE_Shared" version "eedb1a934fb34f009ba72a456626f811"
    {
        Settings = { LocalSpace=false; }
    }
}
```

## Create a function

```json
{
  "action": "standaloneCreate",
  "kind": "Function",
  "asset": "/Game/FX/NF_Product",
  "version": "805fa269adb84390bdb7346b9157139d",
  "declaration": { "operation": "Multiply", "type": "float" }
}
```

The result is a Niagara script with **Function** usage. The numeric form
wires two required inputs `A`, `B` to the native `Add`, `Subtract` or
`Multiply` operation and a `Result` output. Choose `float` or `Vector`
(three components) for all three ports. This leaves existing `.dfm`
module and dynamic input builds unchanged.

Alternatively, supply **only** `scriptGraph` inside `declaration`. Use
the full graph document from a standalone Function read. It must have
`owner` equal to `standalone`, `usage` equal to `Function`, `canRestore`
true, no gaps and no private or external content references. The graph
decoder validates and recompiles a fresh script, then compares the graph.
[Graph support](scratch-graphs.md) can vary independently of numeric
authoring. A graph with unsupported nodes stays readable.

## Inspect and recover

```json
{
  "action": "standaloneRead",
  "kind": "Emitter",
  "asset": "/Game/FX/NE_Shared"
}
```

Read returns the exposed version, version count, object path, dirty flag
and native facts. Emitter reads include parent identity when present and
an inspection-only `stackGraph`. For a Function, inspect `scriptGraph`
including its gaps. Summaries cannot reproduce full assets or historical
versions. Reading never approves a replacement.

Creation checks both memory and disk before and after compilation. An
existing destination always blocks the request, including an unsaved
asset. No force flag authorizes replacement. Keep a single package writer
active in the project. Each successful creation saves one package and
returns `saved`, `inputDigest` and the direct script and parent-chain
dependency fingerprints. Those are input records, not a hand-edit baseline.
Keep the build receipt with the request. They do not fingerprint every
transitive material, shader include or platform setting.

If creation fails, stop dependent builds. Correct the declaration and retry
only at an unused destination. Inspect any file left by a failed save before
choosing a fresh path. Existing parents and consumers remain separate
assets. Roll back by restoring the previous consumer references through
their normal reviewed build workflow. See [build safety](build-safety.md)
for existing generated systems.

## Verification

Run `DreamFX.Native.Standalone` in an isolated test host. The tests require
actual unload before reloading saved packages. They check graph wiring,
owner and version rejection, recovery, private graph isolation, dirty
parent protection, two consumers with distinct overrides, and the source-only
behavior of `from`. Check the run's discovered and completed tests separately.
