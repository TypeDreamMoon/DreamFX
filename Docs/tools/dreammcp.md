# DreamMCP for DreamFX

The `dream_fx` tool uses protocol 1. Its [manifest](../../Resources/DreamMCP.json)
describes the supported actions and argument types. The editor plugin owns the
Niagara operations. It uses Unreal's HTTPServer and the [native Bridge dispatcher](native-bridge.md)
in the same editor process.

## Connect an editor

The endpoint is **off by default**. Start a trusted project with `-DreamFXMCP` to enable
the read and preview actions. Add `-DreamFXMCPWrite` only when reviewed writes are
intended. `-NoDreamMCP` and `-NoDreamFXEditor` override these switches. Ordinary
commandlets do not start a listener. An explicitly requested `-DreamMCPHost`
can answer reads and previews but refuses all writes, even with the write switch.

Use the local DreamMCP client to inspect `dream_workspace` and the `dream_fx` help.
The client reads `Saved/DreamMCP/fx.json`. Keep this discovery file private. It
contains a per-process token. Do not print it, commit it or attach it to bug reports.
The listener uses loopback on port 47800 by default, or the supplied
`-DreamMCPPort=<port>`, with up to 15 additional ports if the first is occupied.
Non-loopback listener settings, nonlocal peers, requests without the token and
requests carrying an Origin header are refused. Prefer `DREAM_MCP_TOKEN` to command-line
credentials if you need a caller-supplied token.

The first live DreamFX endpoint owns discovery for the project. A second editor or
host leaves that record alone. Close the owning endpoint before starting a replacement.
A clean shutdown removes only a record whose PID and random instance ID both match.
If a host loses its parent or accepts shutdown, it withdraws discovery before exiting.
Engine pre-exit and module shutdown retry any unfinished cleanup. An interrupted
process can leave a stale record, which a later startup can replace once the recorded
process is gone. Unrecognized records block startup.

UE HTTPServer exposes a process-wide start operation. DreamFX checks discovery
ownership and reserves its route before invoking it. Enabling the endpoint can
also start listeners registered by other plugins. DreamFX removes only its own route
when it exits.

## Read and preview

The MCP action names are lowercase. Use `read-scope` for the Bridge's `readScope`
and `preview-edit` for `previewEdit`. Request arguments go in `args`:

```json
{"action":"outline","args":{"asset":"/Game/FX/NS_Sparks.NS_Sparks","budgetBytes":16384}}
```

For a source, supply a project-relative path with forward slashes, for example
`Plugins/DreamFX/DreamSource/FX/CheatSheet/NS_CheatSheetSparks.dfs`. The file must
be in a configured DreamFX source root. The endpoint resolves the validated project
path once, including when Unreal uses an engine-relative project directory. The
response retains project-relative filenames, including `backupManifest` and
`recoveryDirectory` on a selected native save. Plugin sources are read-only. The scope
and revision returned by one editor must stay with that same editor.

- `capabilities` reports engine capabilities. The HTTP hello response separately
  reports `mode`, `render`, `busy`, `writesEnabled` and the available action names.
- `outline`, `read-scope` and `preview-edit` use the same fields as the
  [native requests](native-bridge.md). Read `data.native` for their results.
- `schema` reads an exact scope, including typed inputs and current static switches on ordinary stacks.
- `compile`, `preview` and `visual-diff` accept an existing `asset` and optional `validation`
  of `cpu` or `strictGpu`. `visual-diff` also takes `reference`. The graphics checks require a
  rendering host. These calls cannot save frames. See [frame checks](native-observation.md).
- `apply-edit`, `undo-edit`, `redo-edit`, `save-selected` and `review-mirror`
  each require `nativeApply: true` on a write-enabled editor. Each still checks
  its own target, selection and review requirements. An empty selection is invalid.
  A refused save can have `pendingSave: true` for an earlier edit. Only the action
  that created the transaction reports that in-memory write in `writes`.
  The mirror writes only to the dedicated review tree. The HTTP surface cannot
  run legacy builds, invoke Adopt, redirect output or approve a lossy rebuild.

### Outline pagination

The default `budgetBytes` is 16384 (range 1024 to 1048576). It covers the complete
UTF-8 JSON body of a successful outline job poll, including the echoed call ID and the
protocol envelope. HTTP headers are separate. Read `data.native.nextOffset` when
present, keep the same target and scope, and use that number as the following
`offset`. Check that the revision still matches before combining pages. Each
page includes whole rows. If the envelope and a single row cannot fit, shorten
the ID or raise the budget. No content is skipped.

## Diagnose a connection

The authenticated routes live under `/dream/fx`. A direct protocol client sends
`GET /hello`, then `POST /call` with a unique string `id` alongside `action` and
`args`. A 202 response identifies a queued job. Poll `GET /jobs/<job>`.
`POST /jobs/<job>/cancel` cancels queued work. A running editor operation is
synchronous on the game thread and cannot be interrupted. One job runs at a time
and the endpoint retains the latest eight results in memory. A timeout does not
prove failure. Inspect the job and re-read state before deciding whether to retry.
`POST /shutdown` works only for an idle host. An editor always refuses it.

A completed job has `result.ok`, `outcome`, `reason`, `summary`, `diagnostics`,
`writes`, `artifacts`, `data` and `next`. The Bridge envelope is in `data`.
Unknown actions return 404, malformed calls 400 and disabled writes or a busy
session 409. A refused action never falls back to the file mailbox or starts a
second process. No WebSocket or dedicated DreamFX host commandlet is required.
