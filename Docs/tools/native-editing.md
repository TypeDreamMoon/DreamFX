---
title: Native Niagara inspection and editing
description: Choose the owner of a change, inspect the active stack, review one edit and verify its effects.
---

# Native Niagara inspection and editing

The [three practical exercises](../getting-started/native-walkthrough.md) cover
shared source, an artist-owned effect and an intentional GPU failure.

Start with **Review** in the [workbench](workbench-review.md) or use the
[editor Bridge](native-bridge.md). A live editor is the only place to inspect
unsaved asset edits, reuse a draft revision or operate on the current undo history.
Use the [offline JSON driver](native-driver.md) for a closed project.

## Choose the owner

| What is open | First read | Where a change goes |
| --- | --- | --- |
| A system built from a DreamFX source | `outline` with `source` | A [reviewed source literal](source-scopes.md). Build the same reviewed source separately. |
| A source buffer with unsaved changes | Include the complete `buffer` and its client `bufferRevision` | Apply the proposed replacement in the owning client. |
| A system created in Niagara | `outline` with `asset` | A [temporary copy](native-scopes.md) by default. Only the supported Gravity input has an explicit live transaction and a separate selected save. |
| A shared emitter or parent source | Inspect the declaration and its consumers | Make a local override in the intended consumer. |
| A private script | `graphOutline`, then `readGraph` | [Restore a checked catalog](scratch-graphs.md) to a new target. Unknown script state stays visible as a gap. |
| A lightweight emitter | `stateless` with `operation: "inspect"` | Use [independent Stateless operations](stateless.md) for supported samples. Ordinary source builds refuse a mixed target. |

Use one target field per request. Follow the response's `nextOffset` without guessing
an array position. The default outline limit is 16,384 UTF-8 bytes, including the JSON
response envelope on the CLI, the Bridge and the final DreamMCP poll. A full read can
be larger. The revision covers the complete scope. Discard a previous proposal after
a conflict, an engine restart or a new buffer version.

## Read the actual inputs

Use an exact address returned by the outline. This example reads the type, visibility,
static switches and available enum choices for one module on the sample source.

```json
{"action":"schema","source":"NS_CheatSheetSparks.dfs","scope":"/emitter/Sparks/stack/EmitterUpdate/module/EmitterState"}
```

The source path builds a temporary system in memory. The asset path queries a private
copy of the live stack. Neither uses a potentially outdated module index. An unavailable
script, invalid alias or unsupported event or stage address returns a reason. Use
`readScope` for those declarations. `canPreviewEdit` indicates a candidate for review.
When assembling a transient system, DreamFX isolates Niagara's undo records and
drops them before waiting for compilation. An active transaction blocks this
operation with [DFX5097](../diagnostics/DFX5xxx.md#dfx5097). Finish that edit
before trying again. Only a successful `previewEdit` can supply a review ID. The final apply operation
checks the ID, the selection, ownership and the revision again.

Use `scope: "/"` for a system's source settings, or `scope: "system/settings"` for
its asset settings. The full [settings inventory](../language/settings-registry.md)
can also be read directly with `{"action":"settingsSchema","scope":"all"}`.

For a system or emitter, the scoped `schema` adds a `valueState` on each field.
A `source` or `buffer` value contains the exact declaration text with its file,
line and `valueScope`. An `asset` value carries the live snapshot's Unreal text,
including inactive settings when present. These strings use different formats.
`undeclared`, `ambiguous` and `unavailable` carry no value. For an unavailable
nested member, inspect its complete parent record with `readScope`. The registry's
export and generation directions do not authorize a live setting edit.

## Verify the result

- [Compile and inspect frames](native-observation.md) on a copy. Use [strict GPU validation](gpu-validation.md) to check actual shader maps.
- [Export a review mirror](review-mirror.md) to compare native changes in version control. It is never used as build input.
- Check [package revisions](package-revisions.md) before saving and preserve [recovery evidence](recovery.md) when something fails.
- Check the [engine capabilities](capabilities.md) and the [sample evidence](native-baseline.md) separately. Availability of a field does not prove its runtime behavior.

## Create shared assets

[Standalone emitters and functions](standalone-assets.md) use explicit new destinations.
Ordinary `.dfe` composition keeps its existing behavior. [Effect Types, collections and
instances](native-support.md) can also be created using a [reviewed batch](native-asset-batch.md).
Use the [Data Channel actions](data-channels.md) to check the field contract, create
a writer and reader pair, then send an actual typed payload. A failed multi-package
operation lists its completed packages. Resolve the failure before requesting a new review.

## Disable or roll back

Leave the [local HTTP endpoint](dreammcp.md) and automatic mirror paths disabled
when they are not needed. To stop an active endpoint, restart the editor without the
opt-in flags. Source builds still use the [loss review](build-safety.md). Keep the
original source files, approved snapshots and saved asset backups together. Before
checking out an earlier plugin version, preserve any new event groups and platform
records it cannot interpret. Rebuild the old editor module on a separate clean host
and compare the restored input there before saving over a shared destination.
