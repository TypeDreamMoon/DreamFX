# Inspect an existing Niagara system

Use the editor service `UE::DreamFX::Editor::RunNativeScope` on the game thread.
Point `asset` at one complete system object path. The reader prefers the loaded object,
including unsaved edits. A cold read may load an existing package and its dependencies.
It does not create an editor view model, run a decompiler, materialize scripts, adopt
the asset, build it or save it.

```json
{"action":"outline","asset":"/DreamFX/CheatSheet/NS_CheatSheetSparks.NS_CheatSheetSparks","budgetBytes":16384}
```

- Check `managed`, `dirty`, `source` and any `readOnlyReason`. Managed systems stay source-owned.
- If `diskBlocked` names a [package revision conflict](package-revisions.md), preserve both
  versions before reloading. An editable draft may still be available.
- Each entry of `scopes` has a `scope`, `kind`, `name` and opaque `revision`. The optional
  `scope` request field restricts the outline to a subtree.
- While `truncated` is true, send `nextOffset` as `offset` on the next call. Restart
  if the root revision changes. The compact JSON result budget ranges from 1024 to
  1048576 bytes. The CLI, file Bridge and DreamMCP include their complete JSON result
  envelope in that limit. The reader
  still walks the whole system for each page.
- Use `readScope` with a returned address to read the complete `detail` of that row.
  A unique short name also works for reading. Ambiguity returns `candidates`.
  Never persist array positions as addresses.

```json
{"action":"readScope","asset":"/DreamFX/CheatSheet/NS_CheatSheetSparks.NS_CheatSheetSparks","scope":"Gravity"}
```

The inventory covers editable reflected settings, user parameters, emitter handles,
stack scripts including event and stage usage IDs, function calls on the parameter
map chain, override pins, rapid iteration inputs, custom HLSL and renderers.
A rapid iteration value can be shadowed by a pin. Read the pin before interpreting
it. Object-valued parameters include their storage kind and loaded reference. This inventory is
for navigation and conflict checks. It cannot reconstruct an arbitrary system.

Revisions are scoped to one project and editor session. Their input includes the
loaded object, the inspected state of **all** rows, graph and pin data, package
dirtiness, disk content including package sidecars, embedded curves, private graphs
and directly referenced module, Effect Type and parent packages.
The response budget and display offset never enter the revision.
Changes outside the selected row can invalidate it. Re-read after a conflict,
an editor restart, a reload or a graph rebuild.

After building the plugin's CheatSheet sample, run `DreamFX.Native.Scopes.Read`
and `DreamFX.Native.Scopes.Conflicts`. The latter duplicates a renderer and
changes only the end of a long HLSL body on a private fixture.

## Review one Gravity literal on a draft

For an unmanaged system, read the **full** address of the existing GravityForce
`Gravity` input. Only the stock CPU particle-update module, enabled and without
an inherited emitter or an override pin, is eligible. `editable` identifies a
candidate. The preview resolves the live schema and checks the current literal
on a separate transient system before changing it. It checks any dependent
interpolated spawn store, forces VM compilation and reads the value back. It
does not verify GPU shaders or the rendered appearance.

1. Send `previewEdit` with `asset`, full `scope`, `revision` and a `value` string
   such as `"(0, 0, -450)"`. The default `target` is `"transient"`.
2. Review `oldValue`, `newValue`, `target` and `draftCompile`. A successful review
   is valid for five minutes in the same session. A new preview of this asset
   supersedes the previous review.
3. Send `applyEdit` with the same request fields, the returned `reviewId` and
   `selected` containing exactly the full scope string. Validation is repeated.
   The identifier is consumed before applying.
4. The latest applied draft is available at `draftAsset` until another draft
   is applied or the editor exits. Use `readScope` against it to inspect the
   result. The original keeps its value and dirty state.

`DreamFX.Native.Scopes.Draft` exercises an isolated, already dirty copy, invalid
values, a stale request, altered selection, duplicate delivery and draft readback.

## Apply one explicit native transaction

For an in-memory edit of the actual asset, specify `target: "native"` on **both**
the preview and apply requests. This is limited to an existing, fully loaded,
writable, CPU-only `/Game/` system in an idle editor. The package must have a
single asset and no existing unsaved edits. Open it in Niagara with rapid
iteration enabled and wait for the VM to be current. Source-owned assets,
commandlets, PIE, nested transactions and baked rapid iteration are refused.

The apply step repeats the draft checks, checks the same editor instance,
modifies only the script stores in a scoped Undo transaction and compares the
other inspected rows. It returns `transactionId`, the updated `revision` and
`pendingSave`. Use the editor's Undo and Redo controls and read again after either
operation. The service never undoes an arbitrary previous transaction.
A verification failure restores only values still owned by the operation.
If restoration cannot be proved, inspect the unsaved system before proceeding.

Run `DreamFX.Native.Scopes.Transaction` in an isolated editor test host. It uses
a unique temporary project package and checks that its own transaction ID is
on top before invoking Undo or Redo.

## Save only the reviewed asset

After an explicit native apply, request `saveSelected` with the same `asset` and
`scope`, the **post-apply** `revision`, and `selected` containing that single
**asset object path**. No selection, an empty array or more than one item fails.
The save checks the pending operation in this editor session, the same asset
editor, current package contents and other recorded state. This includes
package-level metadata, per-object metadata and the persistent fields of
Niagara editor objects such as playback range and stack notes. An artist's
edit after apply can change the revision even when the package was already
dirty. A stale save is refused before creating an archive and preserves the
unsaved work. Review the current asset in Niagara. There is no save-all fallback.

A verified original is placed in the [recovery archive](recovery.md) before
saving. The response includes `backupManifest`, `recoveryDirectory`, `saved`,
`dirty`, `pendingSave` and a fresh revision on success. Archive identifiers
do not grant permission to rebuild. A failed save keeps the in-memory value
dirty. If `manualRecovery` is true or recovery evidence is incomplete, inspect
both versions before taking any action. A post-save verification error can
return `saved: true`. Never assume an error means the file is unchanged.
Close the editor before using the offline recovery tool.
