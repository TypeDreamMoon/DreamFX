# Native actions in the running editor

Use [the file Bridge](editor-integration.md#the-bridge) or call **Execute Request** in the
DreamFX editor library on the game thread. Both return the same JSON. The file transport
requires `protocol: 1`. Use a fresh filename-safe `requestId` and write the request to a
temporary file before renaming it into `Requests/<requestId>.json`. Inspect the matching
response before doing anything else. A timeout leaves the outcome unknown. Re-read the
target before attempting a write again.

For the optional [DreamMCP endpoint](dreammcp.md), use lowercase action names and
read the same response under `data`.

## Read a system

For a system already in the editor, substitute its object path.

```json
{"protocol":1,"requestId":"scan-1","action":"outline","asset":"/Game/FX/NS_Sparks.NS_Sparks","budgetBytes":16384,"offset":0}
```

The response has `ok`, `message`, `diagnostics`, `durationMs`, `protocol` and `requestId`.
The native service result is in `native` even when a service error carries details. Check
`ok` first. For another page use `native.nextOffset` when present. Copy the exact `scope`
from a row of `native.scopes`. A row's summary is for navigation only.

```python
import json
import unreal

def request(**fields):
    raw = unreal.DreamFXEditorLibrary.execute_request(json.dumps(fields))
    reply = json.loads(raw)
    if not reply["ok"]:
        raise RuntimeError(reply["message"], reply.get("native"))
    return reply["native"]

system = "/Game/FX/NS_Sparks.NS_Sparks"
page = request(action="outline", asset=system)
row = page["scopes"][0]  # inspect a row, then choose the exact input before editing
detail = request(action="readScope", asset=system, scope=row["scope"])
print(detail["revision"], detail)
```

For source reads, supply `source` (a .dfs path) instead of `asset`. For an unsaved
source, send both `buffer` (the complete text) and `bufferRevision` on every request.
The Bridge preserves scope addresses, revisions, buffers and structured errors in full.
Native results leave the build diagnostic table alone.

## Request compiler evidence

A single `build` request takes `sourceFile`, the path to a .dfs file. It can save the
generated package. To require real GPU validation, include `"strictGpu": true`.
Strict mode rejects `verify`, batch scope and other file kinds. It requires a rendering
RHI and at least one enabled GPU emitter. Inspect the response's `compile` object for
`cpuVm`, `gpuTranslation`, `shaderMap`, `rhi`, `target` and individual script results.
A missing report or a stage marked `NotRun` provides no evidence for that stage.
A successful compile still requires a separate frame capture for visual validation.

## Review and commit one change

1. Read the exact input. Pass its `scope`, `revision`, the same target and a string
   `value` in DreamFXLang literal syntax to `previewEdit`. Use `target: "native"`
   for a review intended for an unmanaged asset transaction. Inspect the old and
   proposed values. For an unsaved buffer, stop here and apply the returned replacements
   in the client that owns the buffer. There is no disk approval for a buffer preview.
   Otherwise retain the returned `reviewId`.
2. Only after approval, submit `applyEdit` with the same fields, the review ID,
   `selected: ["<exact scope>"]` and the JSON boolean `nativeApply: true`. A
   changed revision requires a fresh read and review.
3. A change to an unmanaged asset may remain dirty in memory. To save it, submit
   `saveSelected` with the same asset and scope, the new revision, `selected` containing
   exactly the asset path, and `nativeApply: true`. Use editor Undo for native transactions.
   For supported source edits use `undoEdit` or `redoEdit` with the current source, scope,
   review ID, revision, selected scope and explicit write flag.

Every native write, including `reviewMirror`, requires `nativeApply: true`. This flag
does not approve losses, bypass review or turn a read into a write. Legacy commands keep
their own write semantics. For example, `pull` requires a JSON boolean for `apply` and
a string for any supplied `text` buffer. An invalid buffer cannot select disk mode.
