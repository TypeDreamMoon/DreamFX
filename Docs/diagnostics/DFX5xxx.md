# DFX5xxx --- Generation and asset writing

> The block between the generated markers is written by `.skill/gen-diagnostics.ps1`.
> Everything below a marker is written by hand and survives a regeneration.

## DFX5001

<!-- generated:begin DFX5001 -->
**Severity** error

**Message**

```
Stack '%s' has no Niagara script usage mapping.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:1257`
<!-- generated:end DFX5001 -->

**Cause.** A stack kind with no Niagara script usage behind it. Every kind the parser can produce
maps today — the six fixed stacks, `OnEvent` and `Stage` — so reaching this means a new stack kind
was added to the enum without extending `ScriptUsageForStack`.

**Fix.** Use one of the mapped stacks; if you are adding a kind, extend the adapter's mapping pair
(`ScriptUsageForStack`, `StackForScriptName`) together.

## DFX5002

<!-- generated:begin DFX5002 -->
**Severity** warning

**Message**

```
This system declares no emitters, so it will produce nothing.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2474`
<!-- generated:end DFX5002 -->

**Cause.** A system with no emitters compiles and produces nothing.

**Fix.** Add an `Emitter` block.

## DFX5003

<!-- generated:begin DFX5003 -->
**Severity** info

**Message**

```
'%s' is not declared in this source, so its existing modules are left as-is: %s
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4199`
<!-- generated:end DFX5003 -->

**Cause.** Declaring a stack means taking it over; a stack this source never mentions keeps whatever it had. `CreateNiagaraSystem` puts a `SystemState` in `SystemUpdate`, and clearing it wholesale would make every `.dfs` without an explicit `SystemUpdate` produce a system that never runs. Informational so the difference is visible rather than silent.

**Fix.** Nothing, usually. To take the stack over, declare it -- an empty `SystemUpdate = { }` clears it.

## DFX5004

<!-- generated:begin DFX5004 -->
**Severity** info

**Message**

```
No Material was set, so the engine default was applied: %s. Write 'Material = \"...\";' to choose your own.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4479`
<!-- generated:end DFX5004 -->

**Cause.** A renderer with no `Material` gets the engine default, which is why an untextured effect still draws.

**Fix.** Write `Material = "...";` to choose your own.

## DFX5015

<!-- generated:begin DFX5015 -->
**Severity** error

**Message**

```
Emitter '%s' has no record in the last build's plan.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4241`
<!-- generated:end DFX5015 -->

**Cause.** The previous incremental snapshot has no matching emitter. It cannot identify a safe set of existing stack nodes.

**Fix.** Allow the normal full rebuild fallback. If that fails, verify the emitter alias and review the previous build stamp.

## DFX5020

<!-- generated:begin DFX5020 -->
**Severity** error

**Message**

```
The last build of this stack recorded %d module node(s) for %d module(s), so its nodes cannot be addressed.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2919`
<!-- generated:end DFX5020 -->

**Cause.** The old plan and its stored node list disagree. An incremental edit cannot unambiguously select modules.

**Fix.** Check the stack in Niagara, preserve unsaved edits and rebuild the reviewed source in full to refresh its plan.

## DFX5027

<!-- generated:begin DFX5027 -->
**Severity** error

**Message**

```
Could not read native parent defaults: %s.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2227`, `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2307`
<!-- generated:end DFX5027 -->

**Cause.** An explicit default changes a native parent's parameter type, or Niagara could not apply the emitter's declared or inherited defaults.

**Fix.** Preserve the inherited parameter type and correct the value, binding or graph condition identified by the accompanying adapter error before rebuilding.

## DFX5030

<!-- generated:begin DFX5030 -->
**Severity** error

**Message**

```
Disk revision changed. Preserve both versions and review before saving. %s
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5161`, `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5338`, `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5343`, `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5581`, `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5793`, `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1436`
<!-- generated:end DFX5030 -->

**Cause.** The generator refused a write to a dirty or changed live package, or the destination could not be saved. Read-only files, a source control lock and an invalid destination can also trigger this message.

**Fix.** Preserve unsaved changes first. Resolve the conflict, reload the intended version and build the reviewed source again. For a file error, check permissions and checkout status. A failed save cannot establish an up-to-date build stamp.

## DFX5031

<!-- generated:begin DFX5031 -->
**Severity** error

**Message**

```
Missing previous event stack identity or module names.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4583`
<!-- generated:end DFX5031 -->

**Cause.** Incremental generation could not find a previously recorded handler identity or its module names. A receiver may have multiple [event handlers](../language/events-and-stages.md) with distinct IDs.

**Fix.** Verify the current source and the receiver's event group, then rebuild the complete system to refresh its plan. Keep the IDs stable across reordering. Review a reported ownership conflict before replacing any native handler.

## DFX5032

<!-- generated:begin DFX5032 -->
**Severity** error

**Message**

```
Emitter '%s' declares two Stage blocks named '%s'. Stages are identified by name; rename one.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2355`, `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4663`
<!-- generated:end DFX5032 -->

**Cause.** One emitter declares two `Stage` blocks with the same name. The write side
creates-or-reuses a stage by its name (the engine UI's own identity for stages), so both blocks
would land on one stage and it would silently hold whichever stack was written last. The same code
carries adapter-reported stage failures at build time — a slice that was never closed, a stage on
the asset whose class is not the engine's generic stage.

**Fix.** Rename one of the blocks. Stages within one emitter are identified by name, so each needs
its own.

## DFX5033

<!-- generated:begin DFX5033 -->
**Severity** error

**Message**

```
Emitter '%s' declares Stage blocks but simulates on the CPU. Simulation stages are a GPU feature: set `SimTarget = GPU` in the emitter's Settings.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4695`
<!-- generated:end DFX5033 -->

**Cause.** An emitter declares `Stage` blocks while simulating on the CPU. Simulation stages are a
GPU-compute feature; a CPU emitter cannot run one, and Niagara's own complaint arrives later as a
compile error naming no source line. The check reads the live emitter rather than this file's
`Settings`, because a `from` emitter can be GPU without the `.dfs` saying so.

**Fix.** Set `SimTarget = GPU` in the emitter's `Settings` block (with a `FixedBounds`, which GPU
emitters cannot compute for themselves), or delete the `Stage` blocks.

## DFX5034

<!-- generated:begin DFX5034 -->
**Severity** error

**Message**

```
Emitter '%s' uses 'as %s' on two module calls. Node names are unique per emitter; rename one.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2434`
<!-- generated:end DFX5034 -->

**Cause.** Two module calls in one emitter carry the same `as <name>` suffix. The suffix names the
function call NODE, `Output.<node>.<value>` links resolve by that name, and node names are unique
per emitter graph — two claimants would leave every such link resolving to whichever node the
traversal happens to meet first.

**Fix.** Rename one. The decompiler only emits `as` with the original asset's node names, which
are unique by construction, so this fires on hand-edited sources.

## DFX5035

<!-- generated:begin DFX5035 -->
**Severity** error

**Message**

```
'%s' is still open in the Niagara script editor. The rebuild was cancelled to protect its editable copy. Close the editor, then rebuild again.
```

**Raised by** `Source/DreamFXEditor/Private/UI/DreamFXEditorGeneration.cpp:46`
<!-- generated:end DFX5035 -->

**Cause.** The target Niagara script editor could not close, for example because its close confirmation was cancelled. Its editable copy could overwrite the generated graph if rebuilding continued.

**Fix.** Resolve the editor's pending changes and close it, then rebuild. Editors that close successfully are reopened after generation completes.

## DFX5036

<!-- generated:begin DFX5036 -->
**Severity** warning

**Message**

```
OnEvent source '%s' is an id no emitter in this system answers to, so this handler never fires. Point it at the emitter that raises the event, or delete the handler.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4601`
<!-- generated:end DFX5036 -->

**Cause.** An `OnEvent` header's `Source` is an id no emitter in this system answers to, written the
way the decompiler writes one it cannot resolve: `` `<unresolved GUID>` ``. Two things produce it. A
handler carried into a copied system keeps the id it had in the system it came from — nothing remaps
it on copy, so several systems end up sharing one stale id. Or the source emitter was deleted and the
handler stayed behind.

The handler is written back with that id, so the round trip is faithful, but it can never fire: the
runtime builds its event-handler lookup from the id's **string form** and then finds the event set by
**name** (`NiagaraEmitterInstanceImpl.cpp:418-419`, the lookup at `:1307`), and no emitter answers to
a guid. The asset is in exactly the same state — this is a fact about the asset, not about the text.

**Fix.** Decide which emitter in the system was meant to raise `Event` and name it in `Source`.
The source may appear before or after the receiver in the document: handlers are added after all
emitters exist. If nothing raises that event any more, delete the handler and
the modules its stack carried — that drops facts from the asset, so the build safety gate has to be
told (`-Force`) and its report lists what went. Rebuild afterwards: the warning stays until `Source`
names a live emitter.

## DFX5037

<!-- generated:begin DFX5037 -->
**Severity** error

**Message**

```
The module DreamFX generated for this DynamicMesh did not parse (%s is the text). This is a DreamFX defect -- report it with the .dfs:\n%s
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXDynamicMesh.cpp:946`
<!-- generated:end DFX5037 -->

**Cause.** The `.dfm` text DreamFX generated for a `DynamicMesh` block did not parse. The text is the generator's, so this is a DreamFX defect rather than an error in the source; the message carries the parser's output and the path of the generated text under `Saved/DreamFX/DynamicMesh/`.

**Fix.** Report it with the `.dfs` and the generated file the message names.

## DFX5093

<!-- generated:begin DFX5093 -->
**Severity** error

**Message**

```
'MaterialParam' is reserved syntax and is not implemented in v1 (plan section 7).
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:1679`
<!-- generated:end DFX5093 -->

**Cause.** `MaterialParam` is reserved syntax (L8) with no implementation in v1.

**Fix.** Not available. Set material parameters on the material instance instead.

## DFX5097

<!-- generated:begin DFX5097 -->
**Severity** error

**Message**

```
A template preview requires a standalone system and a synchronous, unsaved build.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5446`, `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5506`, `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5515`, `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5894`
<!-- generated:end DFX5097 -->

**Cause.** Direct generation needs a system or module. A transient preview also needs
a synchronous, unsaved system and an isolated editor transaction.

**Fix.** Reference a shared `.dfe` from a `.dfs` with `from`. For a preview, finish any
active editor operation and wait for package loading. If the transaction changed
during preview, discard the result and inspect the editor history before retrying.

## DFX5098

<!-- generated:begin DFX5098 -->
**Severity** error

**Message**

```
Data interface parameter '%s' takes its configuration as a quoted JSON object, the form the decompiler writes.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:1997`
<!-- generated:end DFX5098 -->

**Cause.** A `DI<T>` user parameter's configuration is a quoted JSON object — the same verbatim form a module's data interface input takes, and the form the exporter writes. Anything else here is a value the applier cannot read. The code also reports under DFX5098 when the configuration was well-formed but the engine refused to apply it, which usually means a property name in the blob no longer exists on that interface class.

**Fix.** Write the configuration as a quoted JSON object, or leave the parameter bare — a declaration with no value is a slot to fill at runtime, which is legitimate and silent. `dfx decompile` on a system that already has the interface configured the way you want prints the exact blob.

> **Changed 2026-08-12.** This used to be a warning meaning "declared only, v1 does not apply defaults" (plan 3.5). Configuration is now applied. That scope cut was costing real behaviour: the collision sources and property readers on `NS_Spawn_Ninja_Root` are all user data interfaces, and every mirror default-constructed them — the effect rendered and interacted with nothing.

## DFX5100

<!-- generated:begin DFX5100 -->
**Severity** error

**Message**

```
'%s' is a %s with no generated asset at '%s', and %s
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:834`
<!-- generated:end DFX5100 -->

**Cause.** No previously generated asset was found, and this build has no graph backend to make one. That is rarer than it used to be: an engine that does not export the five declarations still gets the reflection backend, so reaching this means its startup self-check failed and the message names which check it was. See [dfm.md](../language/dfm.md) for the three outcomes.

**Fix.** Read the named check --- it says which engine shape the backend expected and did not find, which is the actual thing to fix or report. Meanwhile, build the module on an engine where a backend does run and commit the asset; any engine loads, references and cooks it normally. Or sidestep the module entirely with an inline `hlsl { }` expression or an existing dynamic input asset.

## DFX5101

<!-- generated:begin DFX5101 -->
**Severity** error

**Message**

```
(built at runtime)
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXDynamicMesh.cpp:228`, `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:716`
<!-- generated:end DFX5101 -->

**Cause.** The `Root="..."` on a `.dfm` does not name a mounted content root.

**Fix.** `Root` is `Game`, empty, or `Plugin.<PluginName>`.

## DFX5102

<!-- generated:begin DFX5102 -->
**Severity** info

**Message**

```
Input '%s' is marked [StaticSwitch]. Tier-one generation (plan 3.3) lowers the whole Body to a single custom HLSL node, which has no branch for a switch to select, so it is written as an ordinary input instead. The body reads it the same way; only the compile-time folding is lost.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1068`
<!-- generated:end DFX5102 -->

**Cause.** Tier-one generation (plan 3.3) puts the whole body in one custom HLSL node, which has no branch for a switch to select, so a `[StaticSwitch]` input becomes an ordinary one. Said out loud because silently downgrading a declared compile-time switch to a runtime value is the kind of difference that surfaces later as a performance question nobody can source.

**Fix.** Nothing -- the body reads it the same way. Only the compile-time folding is lost.

## DFX5103

<!-- generated:begin DFX5103 -->
**Severity** error

**Message**

```
Package '%s' exists on disk but could not be loaded.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:746`
<!-- generated:end DFX5103 -->

**Cause.** The package exists on disk but would not load. Usually a partially written file or one held by another process.

**Fix.** Check the file. If the editor has it open, close the asset and rebuild.

## DFX5104

<!-- generated:begin DFX5104 -->
**Severity** error

**Message**

```
Package '%s' exists but holds no Niagara script named '%s'. Refusing to overwrite it.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:755`
<!-- generated:end DFX5104 -->

**Cause.** The target package exists and holds something other than the expected script. DreamFX refuses to overwrite it rather than replacing an unrelated asset.

**Fix.** Change `Name="..."`, or delete the asset if it really is stale.

## DFX5105

<!-- generated:begin DFX5105 -->
**Severity** error

**Message**

```
Could not create package '%s'.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1117`
<!-- generated:end DFX5105 -->

**Cause.** The package could not be created -- usually an unmounted root or an invalid name.

**Fix.** Check `Root` and `Name`.

## DFX5106

<!-- generated:begin DFX5106 -->
**Severity** error

**Message**

```
Could not wire the module graph. The Niagara schema rejected a parameter map connection.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1216`, `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1241`, `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1250`, `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1264`, `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1341`, `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1350`, `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1367`, `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1379`, `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1387`
<!-- generated:end DFX5106 -->

**Cause.** The Niagara schema rejected a connection while building the module graph. A type mismatch between an input's declared type and the pin it feeds is the usual cause.

**Fix.** Check the input's type. If it is a type Niagara has no pin for, the module cannot take it.

## DFX5107

<!-- generated:begin DFX5107 -->
**Severity** error

**Message**

```
'%s' no longer matches the module asset at '%s', and this build cannot regenerate it. Rebuild it where a graph backend runs and commit the updated asset; %s
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:851`
<!-- generated:end DFX5107 -->

**Cause.** The `.dfm` source no longer matches its committed asset, and this build has no graph backend to regenerate it. Distinct from DFX5100 because the remedy differs: there is an asset, it is simply out of date.

**Fix.** Rebuild the module where a backend runs and commit the updated asset. The trailing half of the message names the check that failed, which is what to fix if you expected this engine to be able to generate.

## DFX5109

<!-- generated:begin DFX5109 -->
**Severity** error

**Message**

```
'%s' references '%s', which does not exist. Create the asset before building (a renderer built against a missing asset renders nothing), or fix the path.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:1788`
<!-- generated:end DFX5109 -->

**Cause.** The renderer references an asset that cannot be resolved in this project.

**Fix.** Check the mount point and object name. Build any dependent material or mesh before the system.

## DFX5200

<!-- generated:begin DFX5200 -->
**Severity** error

**Message**

```
Multiple OnEvent blocks in '%s' need distinct nonzero Id values. Check the handler at line %d.
```

**Raised by** `Source/DreamFX/Private/Parser/DreamFXParser.cpp:1311`, `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2380`
<!-- generated:end DFX5200 -->

**Cause.** Two or more handlers on one emitter lack distinct, nonzero identities.

**Fix.** Give each OnEvent block an explicit stable Id. Preserve existing exported IDs when editing an asset.

## DFX5201

<!-- generated:begin DFX5201 -->
**Severity** error

**Message**

```
Emitter '%s' cannot receive event '%s' from undeclared emitter '%s'.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2461`
<!-- generated:end DFX5201 -->

**Cause.** An event names an emitter that does not exist after source composition.

**Fix.** Use the exact final emitter alias. Update event sources when renaming a producer. Export the whole system when the emitter depends on a sibling.

## DFX5202

<!-- generated:begin DFX5202 -->
**Severity** error

**Message**

```
Cannot reuse the module order in '%s'. %s
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4405`
<!-- generated:end DFX5202 -->

**Cause.** The requested module order cannot be applied safely to the current stack. The aliases, scripts, versions or parameter-map links have changed.

**Fix.** Inspect the named call and its connections. Use a distinct alias per call and allow the normal full rebuild fallback when reuse is unavailable.

## DFX5203

<!-- generated:begin DFX5203 -->
**Severity** error

**Message**

```
Emitter '%s' contains event '%s' with id %s not owned by this source. Review the original source and export the owning system before replacing its event group.
```

**Raised by** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:3371`
<!-- generated:end DFX5203 -->

**Cause.** Replacing this event group would remove a handler that the source and its previous plan do not own.

**Fix.** Export and review the existing system. Keep the original handler ID on its corresponding declaration. Resolve native changes before attempting the rebuild again.

## DFX5204

<!-- generated:begin DFX5204 -->
**Severity** error

**Message**

```
(built at runtime)
```

**Raised by** `Source/DreamFXEditor/Private/Decompiler/DreamFXDecompiler.cpp:2254`, `Source/DreamFXEditor/Private/Decompiler/DreamFXDecompiler.cpp:2582`, `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2184`, `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:3323`
<!-- generated:end DFX5204 -->

**Cause.** An event script or its output graph cannot be matched to a unique usage ID on its owning emitter.

**Fix.** Inspect the named handler, its script and the matching output node in Niagara. Repair missing or duplicate identities before exporting or rebuilding.

