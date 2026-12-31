# Native Niagara support assets

Use one explicit JSON request per asset in the editor's native action interface. These actions create independent Niagara assets. They do not adopt existing packages, modify a system's source or grant permission to rebuild a managed asset.

## Effect types

Preview an explicit long package name first.

```json
{
  "action": "previewSupport",
  "asset": "/Game/FX/NET_Impacts",
  "declaration": {
    "kind": "effectType",
    "frequency": "High",
    "reaction": "DeactivateImmediate",
    "allowLocalPlayers": false,
    "settings": [
      {"qualityMask": 1, "maxDistance": 800, "maxInstances": 40},
      {"qualityMask": 2, "maxDistance": 1400, "maxSystemInstances": 20, "maxGlobalBudgetUsage": 1.2}
    ]
  }
}
```

Review `before`, `after`, `changed` and `canCreate`. A vacant target has a null `before`. To save, submit the same request with `action` changed to `createSupport` and the returned `reviewId` at the top level. A changed review or an occupied package blocks creation. An occupied supported asset can still be compared. The comparison covers the declared fields. Check `gaps` before interpreting equality.

Read the current object, including unsaved state, with `{"action":"readSupport","asset":"/Game/FX/NET_Impacts"}`. Check `dirty`, `declaration` and `gaps`. Non-default unsupported fields such as custom significance handlers, validation rules, emitter settings, visibility or budget curves are reported as gaps. Never treat a projection with gaps as a complete backup.

- `frequency` defaults to `SpawnOnly`. Other choices are `Low`, `Medium`, `High` and `Continuous`. `reaction` defaults to `DeactivateImmediate`. Other choices are `Deactivate`, `DeactivateResume`, `DeactivateImmediateResume` and `PauseResume`. `allowLocalPlayers` defaults to false.
- Supply 1–32 settings rows. Each must enable at least one limit. Distances use centimetres. Instance counts are positive integers. Global budget usage is a positive fraction of the engine FX budget. Omitting a limit disables that check.
- `qualityMask` uses Niagara quality bits, starting with bit 0. Use -1 for every level. The example leaves all other levels unmatched. Each row optionally takes `"profiles":[{"name":"Windows","setMask":1,"enabledMask":0}]` to disable that row for the Windows profile at quality 0. Bits in `setMask` override the base selection, enabled bits must be a subset. Use an installed device profile. Overlapping rules detected by Niagara are rejected.

## Parameter collections

Create the collection before any instance or consumer. The namespace is independent of the package name.

```json
{
  "action": "previewSupport",
  "asset": "/Game/FX/NPC_Weather",
  "declaration": {
    "kind": "collection",
    "namespace": "Weather",
    "parameters": [
      {"name": "Wind", "type": "vec3", "value": [10, 0, -3]},
      {"name": "Power", "type": "float", "value": 2.5}
    ]
  }
}
```

Use short identifiers up to 128 characters, with letters, digits and underscores. The first character cannot be a digit. Names have Niagara's case-insensitive identity. The resulting native names are `NPC.Weather.Wind` and `NPC.Weather.Power`. A namespace already owned by another collection blocks creation. The preflight checks saved registry tags and live collections separately. If a collection saved as `Weather` has an unsaved change to `Wind`, both names remain reserved. Discarding that edit releases `Wind` and leaves `Weather` protected.

The supported types are `bool`, signed 32-bit `int`, `float`, `vec2`, `vec3`, `vec4`, `color` (linear RGBA) and `quat` (XYZW). Use JSON booleans, numbers and fixed-length arrays. The preview shows values at native float precision. Material-driven collections, unsupported types and invalid names have read gaps. A new collection must have at least one parameter.

Run `DreamFX.Native.Support.Collection` for namespace conflicts, invalid tuples, all eight native types, cold reload and a Niagara world collection consumer. `DreamFX.Native.Support.NamespaceReservations` checks unsaved renames and discard.

## Parameter collection instances

Point to the saved collection with its exact package name.

```json
{
  "action": "previewSupport",
  "asset": "/Game/FX/NPCI_Weather",
  "declaration": {
    "kind": "instance",
    "parent": "/Game/FX/NPC_Weather",
    "overrides": [
      {"name": "Power", "type": "float", "value": 2.5}
    ]
  }
}
```

The explicit 2.5 above is deliberately equal to its parent default. A later change in the parent still leaves this instance at 2.5, while Wind inherits future parent defaults. Inspect `effective` for each value and its `overridden` flag. To reset a value, omit its row from the declaration for a **new** instance. An empty `overrides` array inherits every parameter. Existing instances always remain untouched.

The preview includes `parentFacts`, with the complete parent declaration and saved file fingerprint. Resolve missing, dirty, incompatible or stale parents first. A parent edit invalidates a previous review even if the new defaults do not change an explicit override. Stop if any creation fails. After saving each package, read it again in a fresh process before proceeding to consumers. This API does not run a multi-asset transaction.

Run `DreamFX.Native.Support.Instance` for missing, cyclic, incompatible, dirty and stale dependencies, same-value overrides, reset and inheritance across two reloads. The test changes an isolated fixture's parent, exercises a component override and checks the values received by a bound Niagara parameter store.

## Safety and verification

UE 5.8 or later is required. Creation targets are new packages under `/Game/` in project content. Use one writer per host. The review fingerprint binds the project, target and normalized declaration across commandlet processes. Creation checks the constructed object against the review before saving. Only a successful save of a nonempty package reports `saved: true`. A failure with `allocated: true` may leave a new in-memory object or a partial file. Stop dependent work and inspect that exact package in the editor. Preserve any user edits. Choose a fresh path for a retry. No source, provenance stamp, prior package or backup is replaced.

Run `DreamFX.Native.Support.EffectType` in an isolated test host. It checks invalid declarations, stale review, occupied targets, clean reads, save/unload/reload, instance limits, budget and two transient systems sharing the reloaded effect type. Only the active profile and quality are enabled by the fixture. Its base quality mask is zero, so losing the device override changes the result. Niagara's pre-cull decision is checked at 499, 500 and 501 cm with a 500 cm limit. This exercises native scalability, without requiring rendered frames.
