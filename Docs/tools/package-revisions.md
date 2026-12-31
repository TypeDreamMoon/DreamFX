# When a loaded package and its file disagree

A source control checkout can replace a Niagara package while the editor keeps the old object
open. Reading a scope again can still show the old value. A fresh review ID alone cannot resolve
that conflict.

## Recover without losing either version

1. Inspect the package named by the error or the scope response's `diskBlocked` field.
   Keep a separate copy of any unsaved work and preserve the externally changed files.
2. Confirm that the intended content plugin or project directory is mounted. Resolve the
   checkout and any missing or unexpected package segments with the asset owner.
3. Reload the chosen package and its affected dependencies in the editor. Read the scope
   again and review a new preview before writing. Avoid reusing a pending save or old review.

The check never reloads or saves an asset, clears a dirty flag or deletes a sidecar.
The normal [rebuild safety review](build-safety.md) still applies.

## Which operations use the check?

| Operation | What must agree |
| --- | --- |
| [Native scopes](native-scopes.md) | The system and observed dependency packages must match for a native transaction and selected save. Inspection and eligible transient drafts remain available. The pending edit can be dirty at save time. |
| [Source scopes](source-scopes.md) | A disk edit requires the loaded target and loaded module, parent and Effect Type dependencies to match. The caller still owns edits to a supplied buffer. |
| [Review mirror](review-mirror.md) | The clean system must match its saved package before export and again before publication. |
| [Channel pairs](data-channels.md) | The saved channel must match at review and publication. Verification also checks any already loaded consumers. Private channel and module saves retain the staged revision across the move. |
| [Standalone emitters](standalone-assets.md) | The parent chain and declared scripts are checked when resolved and immediately before saving. |
| [Mixed lightweight sample](stateless.md) | A copy review binds the saved source and its module and sprite material dependencies. Creation checks these dependencies on the generated candidate before saving. |

## Limits of the evidence

DreamFX compares the package's loaded path to its current mount and reads the saved revision from
the corresponding binary asset. For packages with a content hash it checks the bytes covered by
Unreal's save hash, excluding any payload trailer. Older engine modules can carry only a per-save
GUID. DreamFX compares that GUID and the loaded size. This cannot detect a same-size corruption
that retains the legacy GUID.

A separate `.uexp`, `.ubulk`, `.uptnl`, `.m.ubulk` or `.upayload` file has no independent loaded
revision in this check. The protected operations refuse these packages even if a file fingerprint
can be calculated now. Keep those files with the asset. The checks inspect individual packages on
request and provide no filesystem lock against another writer.

`DreamFX.Native.PackageRevision.Checkout` saves two versions of one isolated package, replaces
the file before the first saved-state check, restores it and exercises a changed export, a
mismatched path, a pending dirty edit and an unexpected sidecar. The linked features also have
their own refusal and recovery tests.
