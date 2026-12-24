# Reviewing a rebuild that would lose asset data

Keep the driver and the compiled DreamFX editor module on the same revision. **Rebuild the
plugin before running the new driver.** The build driver requires the `DreamFXSafeBuild`
commandlet entry point and its completion record. An older binary cannot resolve that name,
so the driver fails before invoking the old build logic. Direct `-run=DreamFX` users must also
update the binary. Older versions treated `-Force` as permission to lose data.

## Check without saving

Close the editor for this project. Run a full in-memory build of one system.

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 build DreamSource/FX/Effects/NS_Spark.dfs -Force -NoSave
```

`-Force` only skips the provenance freshness check. `-NoSave` runs the comparison even on a
freshness hit. A loss returns a nonzero exit and `DFX8018`. Neither the system package nor its
stamp is saved. The log shows the old and proposed values, a `LossId` and the complete local
`report.json`. A missing value is shown as `(missing)`. `verify` checks provenance and `lint`
checks source syntax and semantics. Neither runs this comparison.

Compare the proposed values with the author’s intent. Prefer adding the missing parameters
or bindings to the source, then repeat the preflight. `pull` can help reconcile existing
literals. Keep the asset editor-authored if the source cannot represent what it needs.

## Confirm an intentional loss

Only a human who has reviewed this exact set of changes should run the following command.
Replace `<LossId>` with the 40 hexadecimal characters in the current report.

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 build DreamSource/FX/Effects/NS_Spark.dfs -Force -AllowLossyRebuild <LossId>
```

The corresponding Unreal commandlet arguments are
`-run=DreamFX -File=DreamSource/FX/Effects/NS_Spark.dfs -Force -AllowLossyRebuild=<LossId>`.
The confirmation requires one full `.dfs` build. A bare flag, multiple files, another mode,
`-All`, `-Incremental` and `-NoSave` are rejected. Systems that generate separate DynamicMesh
module packages cannot be confirmed this way. Those packages need their own review.

The ID binds the full package and source paths, generator version, effective source hash
(including parent sources, emitter references and script compile inputs), original package
bytes, canonical before and after facts, and each loss. The build computes the ID again.
Any mismatch, a missing original, or a clean target refuses the requested write. Review
again after changes. Never script acceptance by copying an ID from a log.

Batch builds, CI, editor rebuilds, Adopt, file watchers and the DreamGUI bridge all retain
the safety gate. A batch can save other successful builds before reporting a failure.
`-DreamFXSaveFailedBuilds` cannot replace an existing system package.

## Inspect the local record

Each loss review has its own directory under
`Saved/DreamFX/BuildSafety/<first 16 ID characters>/<run GUID>/`.

| File | Contents |
| --- | --- |
| `report.json` | Version, target, package filename, source hash, loss ID, decision and full loss records with address, old value, proposed value and classification |
| `before.facts`, `after.facts`, `lost.facts` | Complete comparable facts and the original values that would be lost |
| `original.uasset` and matching sidecars | Byte copies created only for a matching confirmation before saving |
| `manifest.json` | Extension, size and SHA-1 checksum of each verified original file |
| `result.json` | Checksums of files read back after a successful save |

The copy includes existing `.uexp`, `.ubulk`, `.uptnl`, `.m.ubulk` and `.upayload` files.
A failed copy, verification or required report write prevents the package save.
A `confirmed` decision records permission only. A missing `result.json` means the save or its
verification is incomplete. Preserve the backup and inspect the current files before retrying.
Checksums detect changes and copy errors. Use only trusted local manifests.

To preview recovery with the editor closed, run
`dfx.ps1 restore <manifest.json> -Project <project.uproject>`.
See [recovery](recovery.md) before applying it. Keep separate project backups. The comparison
covers the [facts the gate tracks](write-back-coverage.md), including undeclared values inside
retained structures. It does not protect against every authoring decision, such as removing an
entire emitter in source, or simultaneous writes from another process.
