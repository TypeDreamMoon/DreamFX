# Review in the DreamFX Workbench

Open **Tools ▸ DreamFX Workbench** and choose **Review**. The right panel replaces the parameter
controls. Choose **Parameters** to return. The private preview and any parameter overrides stay in
place.

**Capabilities** refreshes the same report available through the native service. The summary names
the engine, RHI, Niagara editing backend and graph backend. Copy the read-only details to inspect
field shapes, content mounts and reasons for missing features. A detected feature still needs
a test on the target engine and RHI.

## Check a private copy

**Compile copy** forces a compile on a temporary copy of the selected in-memory system or template.
The editor waits for completion. It leaves the source, original package, preview component and its
overrides alone. The copy excludes unsaved slider adjustments. Each run replaces the previous report.

Read the CPU VM, GPU translation, ShaderMap and material results separately. **Strict GPU** also
requires an enabled GPU emitter and a current compute ShaderMap. A CPU-only effect can pass an
ordinary compile and fail this strict check. Inspect the report for per-script diagnostics and the
actual RHI. Frame validation stays unrun until you use a [rendered comparison](visual-regression.md).

## Read a declaration

On a selected project asset, **Asset outline** reads the live Niagara system, including unsaved
changes. **Source outline** reads the on-disk file named by the system's DreamFX stamp. Neither
action adopts the asset or opens an editor for it. A private template has no project outline.

Use **Next** to page through the list. Hover a row for its full address and select it to retrieve
the complete scope and its revision. A source scope includes the declaration text. The evidence
below it identifies the owner, dependencies and consumers. The workbench rejects ambiguous paths
and a declaration that changed since the list was read. Refresh the outline to review the new state.

The opt-in [Workbench interaction test](workbench.md#verify-in-a-test-host) exercises these controls
in a real Slate window.
