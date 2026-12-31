# Git review mirrors

`DreamFXReview/` at the project root contains derived text for reviewing native Niagara systems.
Commit the `*.review.json` files you want other people to see. Keep the local ownership records,
temporary files and conflict copies out of Git. Suggested project `.gitignore` entries follow.

```gitignore
/DreamFXReview/.local/
/DreamFXReview/**/*.tmp
```

Use `/DreamFXReview/**/*.review.json text eol=lf` in the project `.gitattributes` to preserve exact
UTF-8 bytes across checkouts. The package `/Game/FX/NS_Sparks` maps to
`DreamFXReview/Game/FX/NS_Sparks.review.json`. A plugin mount gets its own directory. Use a
normal directory for the review tree. Linked paths and overlapping DreamFX source roots are refused.
These files have no source extension. Building, watching source files and Adopt do not import them.

## Export one saved system

Send the following action through the native request dispatcher.

```json
{"action":"reviewMirror","asset":"/Game/FX/NS_Sparks","nativeApply":true}
```

Use a complete, case-correct package name or its matching top-level object path. The dispatcher
returns `status` (`written`, `unchanged`, `conflict` or `refused`), a review `path` and content
`digest` when available, and `gaps` for the inspected graph. Check the error on failure.
The only write is to the review tree. The exporter refuses dirty, unsaved, redirected, managed
and Decompiled systems. Use [Write Back to Source](pull.md) for managed assets.

The JSON includes sorted reflected asset facts, ordered emitter stacks, node and pin data,
connections, and declared Scratch Pad graphs. The separate `parameters` groups retain the exact user
and rapid-iteration parameter names, including module instance suffixes. Each rapid-iteration group
identifies the owner, script usage and usage ID. An object default carries its asset path or an
explicit null. A private or transient reference with no stable asset path produces a gap. Numeric
inputs carry their stored bytes, with a readable number for finite scalar floats.
The snapshot excludes compiled VM facts, layout and
editor comments. A local path or transient reference detected in the rendered text blocks export.
Inspect identified gaps in Niagara, including unresolved private references and lightweight emitters
without a standard stack. A successful review records the observed state. It does not establish
rebuild coverage, compile success or visual equivalence.

Standard stack rows include native emitter links and generated assignments. The reader checks
the system, handle and script usage of each link. A generated setter belongs to its assignment
node. Its ordered variables, defaults and pins travel with the node, and its internal script is
identified by the local node address. Invalid owners and unsupported nodes still produce gaps.
These rows stay review-only, with `canRestore` set to false for the stack.

## Export when artists save

Automatic export defaults to off. Add only the package directories you want to the project's
`Config/DefaultEditor.ini`, using mount names and no trailing slash, then restart the editor.

```ini
[DreamFX.ReviewMirror]
+Directories=/Game/FX
+Directories=/MyContentPlugin/Effects
```

Each entry includes its descendants. Removing the entries and restarting stops automatic export.
The source write-back setting is independent. A successful author save queues work for the next
editor tick. Repeated saves coalesce. Dirty changes after the save block export. Autosaves, play
sessions, commandlets, automated tests, cooking, procedural saves and DreamFX builds do not queue it.
Opening the editor and checking out a review file cannot start an import.

An observed rename or move cancels the stale queued save. Save at the new location to publish
there. A different existing snapshot at the destination causes a conflict even if that file is
owned. The old snapshot always remains available for manual retirement. Moving outside the selected
directories does not opt a new directory in. Rename tracking is session-local. If the editor was
closed during a move, compare both paths explicitly before exporting.

## Conflicts and recovery

Each successful export records the package and a digest of its exact bytes in
`.local/<mount>/<package>.review.json.last`. An identical repeat leaves the review and its record alone.
A fresh workspace can establish ownership of an existing file only when it exactly matches the asset.
Changing or removing an owned file outside the exporter stops the next update, including after a Git
checkout. When writable, `.local/` keeps the proposed snapshot as a separate `.incoming` file.
Compare both versions before doing anything else.

Restore the reviewed bytes and matching local record to resume export. If deliberately changing
baselines, archive both the previous review and its record outside the tree, then export again.
An interrupted writer may leave a `.lock` beside its record. Confirm all writers have stopped and
preserve the files for comparison before moving that lock aside. Publication and recording are
separate writes. A reported record failure requires inspecting the visible snapshot as well.
Avoid checking out files while a writer is running. The local lock coordinates DreamFX writers only.
