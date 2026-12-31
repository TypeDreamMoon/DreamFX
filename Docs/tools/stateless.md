# Native lightweight emitters

The editor action `stateless` reads native emitter handles in system order. The operation runs on the editor game thread.
A normal DreamFXLang export still reports [DFX8017](../diagnostics/DFX8xxx.md#dfx8017) for lightweight emitters.
Inspecting a system never adopts it or changes its source.

```json
{"action":"stateless","operation":"schema"}
```

The response gives the running engine version, the available reflected field types, and separate
`inspect`, `create` and `canReplace` capabilities. A missing native type stays absent from `types`.
`defaultTemplateModules` lists the classes in the installed Niagara default template, in
execution order. `recognizedTemplate` requires an initializer, velocity and solver in that
order with no missing, repeated or third-party module classes. A recognized module list
alone does not enable creation on a different engine version.

```json
{"action":"stateless","operation":"inspect","asset":"/Game/FX/NS_Sparks.NS_Sparks"}
```

Use the exact object path. The reader reports the package dirty flag and the
`name`, `id`, `mode` and `enabled` state of each handle. A lightweight row adds the template,
bounds, seed, feature mask, emitter state, platforms, scalability overrides, ordered spawn records,
modules and renderers. Entries retain disabled settings. Fields carry native types and inspection
text, with a separate `mode` for distribution structs. Text is for review only.
Missing or malformed native members are listed in the row's `gaps`. A successful read alone
does not establish that a source can rebuild the system or that it renders.

Run `DreamFX.Native.Stateless.Discovery` to check schema discovery and the missing-target guard.

## Build a mixed spark system

The UE 5.8 external-edit backend exposes `schema.example`, a complete parameter set for one
standard CPU emitter named Core and one lightweight sprite emitter named Sparks.
Use the returned object as `spec`. Set `operation` to `validate` to build and compile a transient system.
Set it to `create` and provide a fresh package name to persist a validated copy. For example,

```json
{
  "action": "stateless",
  "operation": "create",
  "target": "/Game/DreamFXStateless/NS_S08",
  "spec": {
    "duration": {"mode":"UniformConstant", "values":[1.5]},
    "rate": {"mode":"UniformRange", "values":[12,20]},
    "burst": {"mode":"UniformConstant", "values":[8]},
    "lifetime": {"mode":"UniformRange", "values":[0.35,0.7]},
    "size": {"mode":"UniformRange", "values":[2,5]},
    "velocity": {"mode":"NonUniformRange", "values":[-65,-65,40,65,65,120]},
    "color": {"mode":"NonUniformConstant", "values":[1,0.5,0.125,1]},
    "burstTime": 0.125,
    "qualityMask": -1,
    "rateEnabled": true,
    "burstEnabled": true,
    "velocityEnabled": true,
    "statelessFirst": false
  }
}
```

Use `UniformConstant` or `UniformRange` for the scalar fields. Size and linear RGBA color also
accept `NonUniformConstant` and `NonUniformRange` for independent components. Velocity requires
one of those nonuniform modes. Ranges list all minima followed by all maxima. Use these limits
for this sample.

| Field | Unit and range |
| --- | --- |
| duration | 0.1–60 seconds per loop |
| rate | 0.1–512 particles per second |
| burst | 1–512 particles, integers |
| lifetime | 0.01–5 seconds |
| size | 0.01–100 cm |
| velocity | −500 to 500 cm/s |
| color | 0–16 per component |

The burst time is measured from loop start and must precede the shortest loop end.
At least one spawn must be enabled. The quality mask accepts −1 or a positive signed 32-bit mask.
`statelessFirst` chooses the order of the two handles. Niagara's default template fixes the module
order. The sprite uses Niagara's DefaultSpriteMaterial. The returned `asset` path is suitable for
`inspect` after a fresh load. The compile check covers the system and standard VM scripts.
Render and compare frames separately on a graphics host.

Creation is limited to new `/Game/DreamFXStateless/NS_<name>` packages. A loaded or saved target
blocks the operation. Use a new name to try another complete spec. These packages have no source
ownership stamp. No source changes or per-module edits are supported. Other templates, arbitrary parameter bindings,
expressions, other curve shapes and unverified engine versions remain read-only. A missing engine capability
refuses creation with `DFX8017`. Run `DreamFX.Native.Stateless.Validation` for rejection and recovery.

`DreamFX.Native.Stateless.MixedReload` uses a unique test package, requests Sparks first,
disables Rate and selects quality mask 31. It inspects the native runtime values on both
sides of an unload, garbage collection and reload. It checks that neither an in-memory
nor an on-disk collision permits a second write. The test removes its own unchanged file.
Rendering, hardware execution and visual equivalence require separate graphics tests.

## More initial colors

`schema.distributionModes` lists the permitted modes for each spark field. For a gradient,
replace only the `color` object with the following value.

```json
{"mode":"ColorGradient","values":[1,0,0,1, 0,0.75,0,1, 0,0,1,1]}
```

Supply two to eight linear RGBA stops, evenly spaced on [0, 1]. Niagara samples a
random initial color from this gradient at spawn. For a user parameter, use
`{"mode":"Binding","parameter":"User.SparkTint"}`. This declares a system-local
color defaulting to (1, 0.5, 0.125, 1) and binds the initializer to it. Other names
are rejected. MixedReload runs separate Constant, Gradient and Binding cases.

On a rendering RHI the same reload cases also run the system in a private preview world.
The test samples Niagara's emitter counters at 0.25 s (eight lightweight particles and
three standard particles) and 1 s (no lightweight particles). NullRHI logs that playback
was not run. These counters cannot establish visual equivalence. To compare captures,
create two new packages from the same spec and use the existing control replay workflow.

```powershell
& $dfx preview /Game/DreamFXStateless/NS_Candidate -ReferenceAsset /Game/DreamFXStateless/NS_Original -Seed 42 -Frames 48 -Step 0.025
```

## Review and copy a complete emitter

New mixed samples created with this version store the spark recipe and a baseline of their
native state in editor package metadata. This is independent of DreamFXLang source ownership.
Start with a saved, clean sample and a new destination.

```json
{
  "action": "stateless",
  "operation": "previewCopy",
  "asset": "/Game/DreamFXStateless/NS_S08.NS_S08",
  "target": "/Game/DreamFXStateless/NS_S08_Copy"
}
```

Omitting `spec` requests an unchanged copy. The response contains the full spark `spec`,
a `changes` list with old and new values, a `sourceRevision`, a `review` identifier and the
transient candidate's emitter rows. Preview compiles a private sample and never creates
the target package. The rows describe fresh handles. Their IDs will change on creation.

To change a value or swap the emitter order, attach a complete `spec` to the same preview
request. For example, change `burst` to `{"mode":"UniformRange","values":[9,15]}` and
`statelessFirst` to `true`. Review the two changes. Repeat the request with
`operation` set to `copy` and add `review` from that preview. The action verifies the source
package segments, observed native state, target and complete proposed recipe again before
saving. It rebuilds the sample from the recipe in a new package. Only Sparks and the order
of the two handles are configurable. A tint binding also declares its system parameter.

A stale review, changed native or graph state, missing metadata, unknown distribution or
target collision blocks the copy. Earlier samples and third-party systems remain inspectable.
The editor never replaces the original, adopts source, or treats a lightweight module as
an ordinary stack entry. Run `DreamFX.Native.Stateless.ReviewedCopy` to check unchanged
and modified copies after unload, stale proposals, dirty sources and undeclared changes.
