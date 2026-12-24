# Restoring a DreamFX package

When an approved lossy rebuild writes a Niagara system, DreamFX keeps the original package in the
directory named by the diagnostic. Each approval has its own directory under
`Saved/DreamFX/BuildSafety`. Keep that directory intact until the work is accepted. Its `manifest.json`
describes the originals and `result.json` describes the bytes written by the approved build. Diagnostic
`.facts` files on their own cannot restore a package.

## Inspect first

Close this project, including its background commandlets. From the project directory,
point the recovery tool at **that run's** manifest. The first call only checks the two records, the mount,
the original files and the current package.

```powershell
$manifest = 'Saved/DreamFX/BuildSafety/<loss prefix>/<attempt>/manifest.json'
$tool = 'Plugins/DreamFX/Tools/Recovery/Restore-DreamFXPackage.ps1'
& $tool -Project ./MyGame.uproject -Manifest $manifest
```

After reviewing the printed destination, apply the same operation with explicit approval.

```powershell
& $tool -Project ./MyGame.uproject -Manifest $manifest -Apply
```

On Windows this restores the sidecars first and the main file last. The displaced version is kept
beside the manifest in a new `restore-*` directory. Files are checked again before replacement.
A failed operation attempts rollback in reverse order. For a power failure or a rollback error, keep
the whole directory and inspect the files offline before reopening the project.

## Scope

- The original package must belong to this project's Content folder or one of its project plugins.
  External mounts, redirected directories and a moved project require manual review.
- The original and rebuilt snapshots must both be available. Later edits, unexpected parts,
  corrupt backups and an incomplete save stop the automated restore. There is no override.
- The operation restores the recorded system package, including its recorded sidecars. Source files,
  generated shader assets and dependencies keep their current versions. Reconcile source before
  rebuilding the restored asset. A full project backup remains useful.
- The test fixture in `Tests/Tools/Test-Recovery.ps1` exercises preview, tampering, later edits,
  a file lock halfway through replacement, rollback and restoration.
