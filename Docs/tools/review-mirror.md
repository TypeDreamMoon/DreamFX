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
