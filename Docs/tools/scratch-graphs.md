# Inspecting Scratch Pad graphs

`graphOutline` and `readGraph` inspect the original in-memory system, including unsaved edits.
Neither creates a standalone module nor consults a previously materialized script.
Pass a package or object path in `asset`. Both actions return a `graphs` array in declaration
order. The optional `owner` and `name` filters are exact. A name shared by multiple scopes
returns an error with matching candidates.

```json
{"action":"readGraph","asset":"/Game/VFX/NS_Wind","owner":"emitter:Sparks","name":"Vortex","layout":true}
```

- `system`, `emitter:<name>` and `parent:<name>` identify script containers. Assignment
  nodes do not become additional Scratch Pads.
- The full `graph` contains usage, version settings, variables, node properties and ordered
  pin records. Wires name their opposite ports, for example `n1.p2`. Local GUID tokens
  connect pin defaults and metadata within one graph. They are not stable edit addresses.
- `revision` covers the full semantic graph even when requesting the outline. It excludes
  node positions and comments. Set `layout` to request them separately. It is a review
  checksum, not authorization to replace an asset.
- Check both catalog and script `gaps`. An unsupported node still exposes its original
  class and pins. Versioned scripts expose the current version only. Absolute include
  paths and upgrade scripts are not transported. Keep the original asset in these cases.
- `SerializeGraph` is a review-only C++ entry for a bare stack graph. It does not turn a
  stack into a private module. `ReadScriptGraph` inspects a single script with an explicit owner.

The inspection regression is `DreamFX.Native.Graphs.InspectOriginal`.

## Using the native driver

Use [offline native requests](native-driver.md) with a closed project or the editor
bridge for an already open system. Run the example from the project root with
a fresh result path. Put the JSON above in `read.json` first.

```powershell
$ErrorActionPreference = 'Stop'
& pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 native read.json -Out read-result.json
if ($LASTEXITCODE -ne 0) { throw 'Inspection failed' }
$response = Get-Content -LiteralPath read-result.json -Raw -Encoding utf8 | ConvertFrom-Json -AsHashtable
$catalog = $response.result
if (!$response.ok -or $catalog.gaps.Count -or !$catalog.graphs.Count) { throw 'Review the catalog' }
foreach ($script in $catalog.graphs) {
    if (!$script.canRestore -or $script.gaps.Count -or !$script.graph) { throw 'Review the graph' }
}
$request = [ordered]@{ action = 'restoreGraphs'; catalog = $catalog; save = $false }
if (Test-Path -LiteralPath restore.json) { throw 'Choose an unused request path' }
$request | ConvertTo-Json -Depth 100 | Set-Content -LiteralPath restore.json -Encoding utf8
& pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 native restore.json -Out preview-result.json -Apply
if ($LASTEXITCODE -ne 0) { throw 'Review preview-result.json' }
```

The dispatcher treats `restoreGraphs` as a write-capable action, so the driver
requires `-Apply` even for a transient compile. To save after reviewing the
preview, create another request with `save` set to true and an unused package
name such as `/Game/Review/NS_WindCopy` in `target`. Use a fresh response filename.
A filtered read only contains matching scripts. Include all dependencies when
restoring a catalog that contains private calls.

## Restoring the script catalog

`restoreGraphs` accepts the entire result of `readGraph` as `catalog`. By default it
builds and compiles a transient system. To save, explicitly send `save: true` and
`target` with a new package name under `/Game/`. The response includes `saved`,
`compileStatus` on success and `scope: "scratchScriptsOnly"`.

This creates a **script container**. It contains the declared system scripts and blank
emitter owners for the declared emitter scripts. It does not copy system settings,
module stacks, renderer configuration or runtime bindings. Never replace an effect
with the container. The normal managed rebuild and loss review still apply to effects.
Inherited scripts require their original parents and remain inspection-only.

The transient shell and optional consumer each isolate their Niagara transactions
before compilation. Finish any active editor transaction before restoration. A failed
attempt must leave the previous undo and redo queues intact.

The catalog must contain 1–128 full documents, with unambiguous names within each
owner. The action rejects a catalog with gaps and checks the destination again after
compilation. Invalid input and translation errors create no target package. If saving
itself fails, the error identifies the new in-memory container for inspection.
`DreamFX.Native.Graphs.CompileRecovery` verifies two translation failures followed
by a clean transient compile.

## Saving with external dependencies

A transient compile can inspect an unsaved graph in memory. When `save` is true,
external assets referenced by graph fields, defaults and consumer module calls
must already be saved, clean, and loaded from the current disk revision. The
action captures object identity and package contents before compiling and checks
them again before creating and saving the target. Native types under `/Script/`
and scoped private declarations are resolved separately. A stale, missing or
dirty dependency aborts the save. The action never saves the dependencies.
`DreamFX.Native.Graphs.DependencyRevision` exercises an unsaved public script,
a dirty saved script, dirtiness after capture and recovery.

## Optional consumer system

An unfiltered `readGraph` with `consumers: true` additionally decompiles the
consumer stacks on a transient copy. It returns self-contained DreamFXLang text
in `source` plus `privateCalls` checked against native call-node pointers. A
consumer that cannot be represented produces a catalog gap. Omit `consumers`
for script inspection alone.

A `catalog.source` opts `restoreGraphs` into rebuilding the consumer. Its name
is fixed and cannot direct writes. Only the action's explicit new `target`
controls saving. For example, given a module Vortex on Motes and a dynamic
input Gain on the system, the source can contain

```cpp
System(Name="GraphConsumer", Root="Game")
{
    Emitter Motes
    {
        Settings = { AllocationMode=Fixed; PreAllocationCount=32; }
        EmitterUpdate = {
            EmitterState(LifeCycleMode=Self, LoopBehavior=Infinite);
            SpawnRate(SpawnRate=8.0);
        }
        ParticleSpawn = {
            Vector Particles.Velocity = (1.0, 2.0, 0.0);
            float Particles.Lifetime = 1.0;
        }
        ParticleUpdate = {
            `private:emitter:Motes/Vortex`(Strength=`private:system/Gain`(Strength=0.25));
        }
        SpriteRenderer R {}
    }
}
```

This subset admits standard CPU emitters, default sprites, simple particle
assignments, selected stock Niagara modules, and explicit private scripts.
No external source files, inherited emitters, user parameters, custom material
paths, dynamic meshes, events or stages are accepted in this source. Compilation
uses the temporary preview branch of the regular generator. The script objects
move to the new owners before a second compile. Unresolved ownership, foreign
transient references, hidden private call loss or an incomplete export abort the
operation. A successful result reports `scope: "consumerSystem"`.

`DreamFX.Native.Graphs.ConsumerSystem` checks rejected source redirection and
cross-emitter access, a fresh saved package, the update VM bytecode and native
module/dynamic-input pointers after reload, then another independent build from
the exported consumer. It makes no image equivalence claim.

## Scoped DreamFXLang names

Consumer generation and export can use quoted `private:` names only inside the
graph action's synchronous declaration scope. Each scope has an isolated schema
library, and schema probes live in the transient package. A normal build never
receives a cached private alias. `DreamFX.Native.Graphs.ResolutionScope` checks
wrong usage, sibling lookup, nested scopes and isolation from the ordinary cache.

## Script-level gaps

Inspection compares editable script properties to the class default object as
well as checking version settings. A non-default property outside the supported
schema, including validation rules and preview movies, blocks restoration and
reuse of an old extraction. Only a digest of that unrepresented value enters
the review document. For validation rules the digest includes the rule class
and its editable settings. No rule instance, preview file or upgrade code is
created from the digest. `DreamFX.Native.Graphs.NonDefaultScriptFields` covers
the installed No Events rule, a severity change and recovery. UE 5.7 and later
also exercise two preview movie paths. UE 5.6 verifies that the movie field is absent.

An inherited entry carries the immediate native `parentAsset` and `parentVersion`
when addressable. `DreamFX.Native.Graphs.ParentScope` builds a real child instance
and checks that reading and rejecting an inherited catalog preserves the parent
object and its private scripts. Flattening inherited scripts into child declarations
is not supported.

## Existing extractions

`CompareMaterializedScript` compares the private original with an existing standalone
extraction. It reports the first changed semantic path (including node and pin indices)
and refuses comparison if either graph has a gap. It never updates either script.
The Vortex regression compares an independent copy, edits the original in memory,
and requires the next comparison to reject stale HLSL.

`DreamFX.Native.Graphs.Reconnect` checks that swapping physical node storage or
moving a node leaves its revision stable, swapping two real wires changes it, and
deleting and recreating an equivalent branch restores the original revision.

## Restoring a single fresh script

The C++ entry `RestoreScriptGraph` takes an empty `UNiagaraScript` and a full script document.
A graph and a high-level `Body` are mutually exclusive. The v1 reader reconstructs Input,
Parameter Map Get, Custom HLSL, Parameter Map Set and Output nodes. `canRestore` states
eligibility for an attempted restore only. The command still validates the schema and
wire symmetry, checks Niagara's connection rules, compiles, verifies synchronization and
compares the graph after compilation. A failed candidate must be discarded. No package
is saved by this entry point. Ordinary module generation remains unchanged.

`DreamFX.Native.Graphs.Vortex` checks unknown nodes, a broken wire, conflicting source
forms, recovery, the native input default and native wire counts.

Restoration resolves ordinary pin and variable types against the running Niagara
type registry. Loading a UObject with the same path does not establish that it is
a valid Niagara type. Malformed enum and dynamic-add pins are rejected before
Niagara can substitute another type.

With `layout: true`, standalone comment boxes travel in `comments` alongside
the per-node layout. Bounds, text and style are restored outside the semantic
graph. Moving a note or changing its type size leaves graph revisions unchanged.

Parameter definition subscriptions carry the referenced definition assets and
the subscribed variables' external IDs. A missing definition or a changed binding
is an error. Niagara's cached change hash is recomputed. The cold fixture performs
the same name-based synchronization as native PostLoad before its first export.
Graph inspection itself never subscribes an original asset.

## Operators and branches

The same format carries Op, If, Select and Static Switch nodes. Restoring an operation
asks the installed Niagara class to allocate a second set of ports for comparison.
For branches the reader validates persistent port identities, declaration counts and
option ranges before compiling. Both hidden and visible values are retained.
`DreamFX.Native.Graphs.BranchDefaults` uses a native Boolean NOT operation and changes a
Boolean static switch while checking independent values on the two branches.

## Functions and dynamic inputs

Native Function Call nodes retain the selected script version and the original
signature. The catalog resolves private dependencies by owner and name before
compiling callers. An emitter can refer to its own scripts or to system scripts.
An unavailable version, a cycle or a reference to a sibling emitter is an error.
Variable bindings on private callees are resolved against their new metadata.
Function input refresh has a four-pass limit. Unexpected changes to hidden ports
or their defaults fail post-compile comparison.

`DreamFX.Native.Graphs.PrivateFunction` exercises a forward call to a private
function with a Boolean switch, a self-cycle, a bad owner and recovery.
A dynamic input is also part of the four-generation package test.

## Conversions and simulation selectors

Convert nodes preserve ordered sub-property paths, pin references, type flags and
property IDs. Invalid components, mistyped endpoints and duplicate destinations
are rejected. The component regression extracts Y from a float3 and also attempts
to read a missing component. Usage and simulation-target selectors preserve every
option. A standalone function compile uses the CPU branch. A GPU consumer still
requires separate shader and image checks.

## Data interface calls

A signature-only call must match one installed data interface function, including
the version, required input/output counts, CPU/GPU flags, argument names and types.
Execution pins require parameter maps. Variadic tails are preserved and checked
against the serialized call ports. The declaration of a node-owned input can create
a fresh **default** curve, vector curve, color curve, float array or int32 array.
A customized instance stays read-only. `DreamFX.Native.Graphs.CurveFunction` covers
the installed float curve sampler, an unknown function version and a non-default
curve input. Variadic effects and GPU execution need separate consumer tests.

## Map loops, event payloads and tags

Parameter Map For, For With Continue, For Index and Output Tag retain their ordered
ports. An index must have exactly one reachable loop owner. Read Data Set and Write
Data Set require a declared event payload struct. Port names and types are checked
against its ordered variables. Niagara must accept the struct without repairing it.

`DreamFX.Native.Graphs.MapLoops` covers a detached loop index and recovery.
`DreamFX.Native.Graphs.EventPayload` covers a mismatched event field and a one-float
event read/write pair. Standalone module translation cannot establish GPU loop
behavior or runtime event delivery. Test the consumer system for those claims.

## Four-generation regression

`DreamFX.Native.Graphs.FourColdGenerations` makes a Vortex module at system scope,
same-named modules in Left and Right, plus a Gain dynamic input. It changes only
Right. Each generation gets a new package, refuses a second write, unloads, verifies
the object is gone, reloads, recompiles and checks native owners, links and source
synchronization. The next generation receives reparsed JSON after unloading the last
target. This is a cold **package** test within one editor process. It does not claim
a separate process per generation or particle trajectory and image equivalence.

Niagara fills missing persistent IDs on Map Set ports during PostLoad. Those
ports use deterministic local tokens before the first save too. Existing joins
remain intact. After a synchronous private compile, any newly rooted transient
compilation copy must have a direct reference to the original graph's nodes
before it is eligible for release. Pre-existing roots are left alone. The
cold test verifies that the original weak reference actually expires.

On a graphics-enabled editor, run `DreamFX.Native.Graphs.ConsumerRuntime` for
a separate CPU simulation check. Its own saved fixture is unloaded, reloaded
and run in a private preview world at 60 Hz. Two consecutive particle velocities
must match the expected rotation from the dynamic input within 0.0001. A
stationary, missing or ambiguous sample fails. Unreal excludes this NonNullRHI
test from headless NullRHI discovery.

A consumer may include the standard numeric seed, timing values, Boolean system
flags and six-number fixed bounds emitted by the system decompiler. Asset-valued
settings such as EffectType remain unsupported in this isolated source.

Editing HLSL can also refresh its signature and ports. If an earlier difference
or a gap is reported first, comparison additionally identifies a changed original
body by its exact `graph.nodes[…].properties.CustomHlsl` path.
