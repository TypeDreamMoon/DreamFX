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

## Preview one literal

**Fields** shows the settings registry for a system or emitter. On a module or input
it queries the active stack on an isolated system, including enum choices and the
effects of static switches. Search by name, type, displayed value or native property.
The search runs on the current read, without recompiling or changing the selection.
Source rows show declared values. Asset rows show the captured native text. Hover to
inspect a long value, declaration line or input options. Export and build labels refer
to DreamFXLang support. They do not enable editing a live field. The selected input
is highlighted using the editor theme. Choose **Details** to return to the same
declaration and resume a pending edit. A changed revision requires another read.

A supported local literal has an input below its full scope. Enter the replacement using DreamFX
syntax and click **Review edit**. This asks the service to check the exact revision and compile
an isolated copy. Check the highlighted current and proposed values above the destination.
Hover over a dependency or consumer name to see all listed paths. **Details** shows the
complete review response. Choose **Revise** to
invalidate the review and change the value. A failed preview keeps your proposed text.

For a generated system, select the project source declaration. Linked inputs, ambiguous names and
shared or inherited declarations stay protected. On an unmanaged asset the default review targets
a private copy. **Allow native transaction** requests an explicit live edit review when supported.
Previewing either path leaves the original untouched. External unsaved editor buffers are invisible
to this panel. Resolve those before reviewing a file.

## Save, undo and rebuild a managed source

Clear or apply outstanding parameter overrides first. After reviewing the difference, **Save to .dfs**
writes the selected literal only. The service rechecks ownership and the reviewed revision before
writing. The receipt includes a backup path under `Saved/DreamFX/SourceEdits`. The editor suppresses
the matching file notification to leave time for review.

**Undo file edit** and **Redo file edit** use the latest service receipt. An intervening edit or
a changed backup invalidates the request. Review the failure details and the current file before
continuing. Changing the system or refreshing its outline ends this local history.

**Build source** rechecks the exact file, scope, revision, package and loaded system. A changed
destination, stale dependency or unsaved package blocks the build. The workbench runs a single
[protected build](build-safety.md) from the reviewed text and waits for the result. Unrelated
files remain subject to the watcher's normal batching rules. Reload after a successful save.

## Review an unmanaged system

Choose **Asset outline** and select a supported unbound CPU `GravityForce.Gravity` input.
**Review edit** then **Apply to copy** puts a temporary draft in the viewport. **Reload** returns
to the original. The outline and compile checks continue to target the selected original.

To edit the original, enable **Allow native transaction** before reviewing. The service needs a
clean, saved project system with rapid iteration enabled and a current VM. The editor must be idle
outside PIE. **Apply to asset** changes its in-memory value in a named Unreal transaction.
Inspect **Edit Niagara Gravity** in the editor's undo history before undoing anything.
**Save this asset only** submits the exact object and the revision returned by the transaction.
It will not save unrelated assets. Check the backup manifest or failure instructions in the receipt.
Reload to see the saved defaults.

The opt-in [Workbench interaction test](workbench.md#verify-in-a-test-host) exercises these controls
in a real Slate window. It also generates a unique `/Game/Effects/NS_Review_<id>` test asset from
the bundled sparks sample, checks the live Niagara parameter store and package bytes, and retains
the fixture and recovery evidence in the isolated host. During the paused Cinder test it temporarily
disables realtime for the test viewport, seeks backward and checks both Niagara age and the change in
bright particle pixels. This simulates reduced viewport rendering without changing editor preferences
or moving focus to another application. The source build test also changes the destination after
review, introduces an unsaved edit and verifies that a pending bulk batch stays deferred when the
author builds a different system from **Review** or **Apply to source**.
