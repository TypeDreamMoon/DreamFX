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
- Each entry of `scopes` has a `scope`, `kind`, `name` and opaque `revision`. The optional
  `scope` request field restricts the outline to a subtree.
- While `truncated` is true, send `nextOffset` as `offset` on the next call. Restart
  if the root revision changes. The compact JSON result budget ranges from 1024 to
  1048576 bytes, excluding transport framing. This limits response size. The reader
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
it. Object-valued parameters are identified by storage kind. This inventory is
for navigation and conflict checks. It cannot reconstruct an arbitrary system.

Revisions are scoped to one project and editor session. Their input includes the
loaded object, the inspected state of **all** rows, graph and pin data, package
dirtiness, disk content and directly referenced module and parent packages.
The response budget and display offset never enter the revision.
Changes outside the selected row can invalidate it. Re-read after a conflict,
an editor restart, a reload or a graph rebuild.

Run `DreamFX.Native.Scopes.Read` after building the plugin's CheatSheet sample.
