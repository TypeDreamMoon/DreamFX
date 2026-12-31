# Review a batch of Niagara support assets

Use `previewAssetBatch` to plan a group of new [support assets](native-support.md). Each row in `assets` owns one explicit, unused `/Game/` package. An instance can refer to a collection declared later, or to a saved collection outside the batch. Leave an existing parent out of `assets` and supply only its long package name in `parent`.

```json
{
  "action": "previewAssetBatch",
  "assets": [
    {
      "asset": "/Game/FX/NPCI_Wind",
      "declaration": {
        "kind": "instance",
        "parent": "/Game/FX/NPC_Weather",
        "overrides": [{"name": "Power", "type": "float", "value": 4}]
      }
    },
    {
      "asset": "/Game/FX/NPC_Weather",
      "declaration": {
        "kind": "collection",
        "namespace": "Weather",
        "parameters": [
          {"name": "Power", "type": "float", "value": 4},
          {"name": "Enabled", "type": "bool", "value": true}
        ]
      }
    },
    {
      "asset": "/Game/FX/NET_Wind",
      "dependsOn": ["/Game/FX/NPCI_Wind"],
      "declaration": {
        "kind": "effectType",
        "settings": [{"qualityMask": -1, "maxDistance": 800}]
      }
    }
  ]
}
```

## Read the preview

- `order` gives the planned sequence. This example puts the collection first, then the instance, then the effect type. A declaration's `parent` supplies the native dependency. Optional `dependsOn` entries impose additional ordering between batch targets and create no Niagara references.
- `packages` follows **input order**. Inspect each normalized `after` and its `status`. An instance based on a future parent has `after.parentFacts.pending` and a complete projection of `effective` values. The override of Power stays explicit despite matching the default.
- `preflightPassed` and one `reviewId` indicate that every target was checked. A cycle reports its package path through the closing edge. Invalid rows are marked `failed`, their dependents `blocked`, and other unexamined rows `skipped`. A `ready` row in a failed preflight remains unwritten.

Requests can contain 1–256 new effect types, collections and instances. Target identities and collection namespaces must be unique. Dependency spelling must match the package path exactly. The preview uses declarations for future parents and fingerprints saved external parents. It never allocates a target package. A preview token covers the project, order, paths, dependencies, effective values and native declarations.

Run `DreamFX.Native.AssetBatch.Preview` for shared dependencies, cycles, duplicate targets and namespaces, projected values and incompatible overrides without package allocation.
