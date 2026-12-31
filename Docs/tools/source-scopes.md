# Source scopes

Use `outline` for navigation and `readScope` for the full declaration. Both consume one JSON object.
The source must be discoverable in the current project's configured DreamFX roots. Pass an absolute
path, a project-relative path or a unique file name. A duplicate file name needs an exact path.

```json
{"action":"outline","source":"NS_CheatSheetSparks.dfs","budgetBytes":16384,"offset":0}
```

```json
{"action":"readScope","source":"NS_CheatSheetSparks.dfs","scope":"/emitter/Sparks/stack/ParticleUpdate/module/GravityForce/input/Gravity"}
```

The result gives the requested `scope`, its `revision`, the source, package and current dirty flag.
An outline lists `scopes` with the same revision each declaration would have in a full read. Repeat
the request with `offset` set to `nextOffset` until that field disappears. The default budget is 16 KiB
of compact UTF-8 result JSON before transport framing, with a maximum of 1 MiB. A page must fit at
least one row. A `summary` stops at 72 characters or earlier. `truncatedAt` marks the omitted tail.
Read the declaration before editing. Summaries are for display only.

- Treat paths as opaque. The root `/` reads the entire source. A subtree outline includes its root.
  Renaming a declaration can invalidate its path. Module aliases and renderer names distinguish
  repetitions. An ambiguous read fails with `candidates` and never picks by display order.
- The tree includes system parents and emitter fragments after the same merges used for generation.
  Each `text` is taken from a single physical `declaration` file. Read child scopes individually for
  inherited values. `local` identifies declarations in the requested file. `consumers` lists other
  discovered systems that reference this source, including transitive source parents. Override
  shared declarations in the consuming system.
- A full read also returns `value` where a declaration has a value, and `dependencies` including
  source parents, emitter fragments and the loaded system's stamped modules. `literalCandidate`
  describes the shape of a declaration. It does not authorize a write. `diskBlocked` gives a
  reason an entire file cannot currently be edited.
- Supply both `buffer` (the complete unsaved source) and `bufferRevision` (a non-empty client version
  string) to inspect a draft of an existing file. Dependencies come from disk. The buffer owner is
  responsible for its own changes. All `start` and `end` offsets are zero-based, half-open TCHAR
  ranges in the decoded text, including CRLF pairs. Line and column numbers start at one.
- Revisions are local to one editor process. Changes anywhere in the document, to a source
  dependency, the module-source set, the loaded target or its saved package can invalidate a read.
  Restarting the editor or running a fresh commandlet requires another read. A page saves response
  bytes but still resolves and fingerprints the system on every request.

The read path uses the parser and the existing source roots. It never creates a target package,
builds an asset, adopts an unmanaged system or saves a source. Regression tests are
`DreamFX.Lang.ScopeSpans` and `DreamFX.Native.SourceScopes.Read`.

## Preview a local literal

Send `previewEdit` with the exact `source`, `scope` and `revision` from a read and a string `value` such
as `"(0, 0, -345)"`. Pass the same `buffer` and `bufferRevision` on every request for a draft.
Only existing numeric, boolean and numeric tuple literals on user parameters and ordinary module
inputs qualify. Assignments, expressions, linked parameters, static switches, disabled modules,
ambiguous inputs, inherited declarations and DynamicMesh systems cannot be edited this way.

The preview parses the proposed spelling, patches only changed components, recompiles a transient
system and checks the active input topology and the compiled value. Numbers are entered in native
source units. This checks type and representation limits without applying any unit conversion.
The result records `oldValue`, `newValue`, `type`, `diagnostics` and `replacements`. Each replacement
has `start`, `end` and `text`. In buffer mode, check that the draft is still current and apply those
ranges in the returned descending order as a single client edit. No source or package is saved.
An isolated compilation does not prove GPU rendering or approve asset loss. Use the normal build
and its [safety review](build-safety.md) for the generated asset.

`DreamFX.Native.SourceScopes.Preview` reads the cheat sheet system, modifies the gravity of a buffer,
checks that interleaved comments survive and rejects an outdated draft and malformed literals.
