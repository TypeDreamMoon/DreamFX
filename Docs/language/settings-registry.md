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
