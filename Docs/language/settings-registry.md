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
  `Platforms.QualityLevelMask`. Other platform filters require separate support.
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
