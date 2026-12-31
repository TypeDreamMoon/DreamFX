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

Requests can contain 1–256 new effect types, collections and instances. Target identities and collection namespaces must be unique. Unsaved namespace changes reserve both the persisted and pending names across the entire batch. Dependency spelling must match the package path exactly. The preview uses declarations for future parents and fingerprints saved external parents. It never allocates a target package. A preview token covers the project, order, paths, dependencies, effective values and native declarations.

## Commit the reviewed batch

After reviewing the whole result, send the same request with `action` set to `createAssetBatch` and the returned `reviewId` added at the top level. Use one writer per host. Creation repeats the entire preflight before the first save. Changed inputs or parent facts invalidate the review, even if the edit affected an overridden parent default.

For each package the service checks previously committed prerequisites, runs the single-asset preview again and compares its complete result with the reviewed values. A new parent replaces the pending dependency with the exact hash of the saved package. Only a matching preview can proceed through the ordinary support-asset creation service. After saving, the service verifies file presence, records its fingerprint and reads back the in-memory asset. For cold reload verification, issue `readSupport` in a fresh process before using the result in production.

## Failure and recovery

Keep the returned report on failure. `savedCount` counts completed saves, including a package that subsequently failed verification. `stoppedAt` identifies the first failure during execution. `packages` retains the original review snapshot, including any `pending` marker. Each row records `status`, `saved`, `allocated`, and where available `fileHash`, `boundParentHash` and `error`.

A failed save or verification stops all later packages. Earlier saves remain in place and later entries stay `skipped`. Inspect any failed target with `allocated` or `saved` set before continuing. Do not replay the original request. Preserve completed work and outstanding edits, then preview only the remaining vacant targets. Remove order-only edges to already finished targets. Keep the instance's native `parent` path, now a saved external dependency. Review the new plan before creating anything else.

Run the `DreamFX.Native.AssetBatch` automation group in an isolated host.

- `Preview` checks shared dependencies, cycles, duplicates and prospective values without package allocation.
- `Create` observes native save events to check ordering and the bound parent hash, stale review rejection and replay refusal. It unloads the three fixtures and reads the instance first to verify that Niagara resolves its saved collection reference.
- `NamespaceReservations` checks that an unsaved collection rename blocks both names before any package is written, then discards the edit and retries with the released name.
- `StopAndRecover` edits an external fixture parent from a package-save callback. It checks partial success, preserved dirty data, skipped packages and a separately reviewed recovery.
