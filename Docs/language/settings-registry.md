# System and emitter Settings

The build planner, exporter and source write-back share one list of allowed keys.
Only names in this list can address Niagara fields. A native spelling such as
`bLocalSpace` or a whole `Platforms` blob is rejected. `ModulePaths` configures
the generator separately. Renderer blocks use the renderer class schema.

* The system starts from its class defaults. A declared `FixedBounds` box enables
  `UseFixedBounds` unless the source gives the switch explicitly. A stored box
  with the switch off exports both the box and the false switch.
* An ordinary emitter starts from a fresh probe. A child with `inherits` uses its
  versioned native parent. An explicit child value that equals the ordinary
  default still exports when it differs from the parent.
* A disabled control can still hold a value. Export preserves inactive seeds,
  fixed tick intervals and non-default emitter boxes, including dynamic bounds.
  An emitter box leaves `CalculateBoundsMode` unchanged.
* `Enabled` addresses the emitter handle. `QualityLevelMask` addresses only
  `Platforms.QualityLevelMask`. Use `PlatformSet` for an entire selection.
* Export and write-back use `CPU`, `GPU`, `Fixed`, `Automatic` and `Manual` as
  aliases for native enum tokens. Old native tokens remain accepted.

Run `DreamFX.Native.Settings` in a test host for field spelling, disabled controls
and native inheritance. The independent asset-fact traversal is a separate check.

## Inspect the current engine

Send `{"action":"settingsSchema","scope":"all"}` to the editor service.
The optional `scope` accepts `system`, `emitter` or `all`. This read uses the
loaded types. It does not create a probe, read a package or change an asset.

* `engine`, `counts` and `fields` identify this build and the inventory.
  The inventory includes system properties, versioned emitter data and emitter
  handles. It expands registered nested paths such as the quality mask.
* Each field carries its native `owner`, `path`, `status`, `canExport` and
  `canGenerate`. Mapped fields include the source `name`, `kind` and
  `defaultPolicy`, plus applicable enum aliases and implied switches.
  `EditCondition` is the native expression when the engine exposes one.
* Status is `roundTrip`, `readOnly`, `generateOnly`, `excluded` or `unclassified`.
  Counts describe available mappings, not the result of a build or a simulation.
  Inspect `reason` for excluded or unclassified fields. A registered path with
  missing or incompatible reflection data also increases `incompatibleMappings`.
  A newly discovered property never grants write access.

## Reflected settings on UE 5.8

```cpp
Settings = {
    SupportLargeWorldCoordinates = false;
    OverrideCastShadow = false;
    CastShadow = true;
}
Emitter Motes {
    Settings = { Importance = Critical; }
}
```

The two shadow fields are independent. With the override off, the stored cast
value is preserved without turning the override on. This pair is writable
on UE 5.8. On UE 5.9 the pair is read-only because the edit API checks the
previous toggle before accepting a dependent value. Non-default values
produce an export gap and cannot be pulled into source. `SupportLargeWorldCoordinates` and `Importance` are registered
from UE 5.8 onward. Use the reported native enum tokens for the running engine.
Numbers, unknown tokens and raw JSON objects cannot set these new fields.

The exporter omits newly supported system booleans equal to their class defaults.
On a saved asset, removing one of the new settings may reset an existing value.
`reviewImplicitReset` flags these fields. If a reset changes an undeclared fact,
the regular [build safety check](../tools/build-safety.md) stops the save.
Keep an explicit declaration to preserve the intended value.

## Platform selection

In either Settings block on UE 5.8 use the signed 32-bit `QualityLevelMask`
shorthand to change just the mask, or replace the full set with a typed record.

```cpp
PlatformSet = platform(
    QualityLevelMask = 31,
    DeviceProfileStates = [
        profile(ProfileName = "Windows", QualityLevelMask = 3, SetQualityLevelMask = 7)
    ],
    CVarConditions = [
        condition(CVarName = "r.ViewDistanceScale", UseMaxFloat = false, MaxFloat = 3.5)
    ]
);
```

The two masks in each profile are unsigned 32-bit integers. `SetQualityLevelMask`
selects the overridden levels. `QualityLevelMask` enables levels within that
selection. Records preserve order and inactive threshold values. CVar conditions
describe Niagara checks. They never set a console variable. Use the profile and
CVar names for the target project. A profile redirected by the project on load
or listed more than once cannot be rebuilt reliably and is rejected.

Use `platform()` for the native default, including empty filter arrays.
It also clears inherited filters on a child. `QualityLevelMask` alone leaves
the inherited filters intact. Declaring both is an error. The exporter uses
the short form only when no profile or condition would be lost.

Only named, typed arguments listed in the schema's `record` are accepted.
An unknown member, quoted JSON blob or out-of-range mask cannot enter the
native importer. These additions are read-only on UE 5.9 and later. The existing
emitter mask retains its independent write path.

## Scalability overrides

The system and each emitter have separate ordered arrays. Niagara uses the first
applicable system override, so export preserves source order and masks. On 5.8,
an array owns the complete list. `[]` explicitly clears it on a native child.

```cpp
Settings = {
    OverrideScalabilitySettings = true;
    OverrideAllowCullingForLocalPlayers = false;
    AllowCullingForLocalPlayersOverride = true;
    ScalabilityOverrides = [
        systemOverride(Platforms = platform(QualityLevelMask = 3),
            OverrideDistanceSettings = true, CullByDistance = false, MaxDistance = 750.0,
            VisibilityCulling = visibility(MaxTimeWithoutRender = 4.0),
            BudgetScaling = budget(MaxDistanceScaleByGlobalBudgetUse = ramp(EndY = 0.25)))
    ];
}
Emitter Motes {
    Settings = {
        ScalabilityOverrides = [
            emitterOverride(Platforms = platform(QualityLevelMask = 3),
                OverrideSpawnCountScale = true, ScaleSpawnCount = true, SpawnCountScale = 0.5)
        ];
    }
}
```

Switches and values are independent. The distance value above remains stored
even though distance culling is off. System records cover distance, effect and
system instance limits, visibility, budget scaling and cull proxies. Emitter
records cover spawn count scaling. Omitted arguments use the enclosing native
record's defaults, including the budget-specific ramp defaults. No active
machine profile or current quality is baked into the source.

An incompatible record layout prevents a write. UE 5.9 and later expose the
additional fields for inspection only. Non-default values produce export gaps.
Use `settingsSchema` to inspect nested argument names before editing a record.

After a UE 5.8 write, DreamFX reads the native records directly and compares
them with the planned values. A mask-only edit also checks that existing
filters stayed intact. Changed records invalidate cached Niagara platform
selections. A mismatch fails the build before a package save.

## Removing child overrides

A native child stores only its own Settings declarations. An incremental build
that changes a child setting restores the selected parent version before it
applies the remaining declarations. The fast-edit backend rebuilds the affected
emitter. Backends without partial structural edits rebuild the system. Ordinary
emitters keep their settings-only update path.

Restoring the parent can change a previously saved value that the new source
no longer names. The same `DFX8018` review applies to full and incremental saves.
To keep an override, retain its declaration in the child source.
