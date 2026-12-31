# Inspecting Scratch Pad graphs

`graphOutline` and `readGraph` inspect the original in-memory system, including unsaved edits.
Neither creates a standalone module nor consults a previously materialized script.
Pass a package or object path in `asset`. Both actions return a `graphs` array in declaration
order. The optional `owner` and `name` filters are exact. A name shared by multiple scopes
returns an error with matching candidates.

```json
{"action":"readGraph","asset":"/Game/VFX/NS_Wind","owner":"emitter:Sparks","name":"Vortex","layout":true}
```

- `system`, `emitter:<name>` and `parent:<name>` identify script containers. Assignment
  nodes do not become additional Scratch Pads.
- The full `graph` contains usage, version settings, variables, node properties and ordered
  pin records. Wires name their opposite ports, for example `n1.p2`. Local GUID tokens
  connect pin defaults and metadata within one graph. They are not stable edit addresses.
- `revision` covers the full semantic graph even when requesting the outline. It excludes
  node positions and comments. Set `layout` to request them separately. It is a review
  checksum, not authorization to replace an asset.
- Check both catalog and script `gaps`. An unsupported node still exposes its original
  class and pins. Versioned scripts expose the current version only. Absolute include
  paths and upgrade scripts are not transported. Keep the original asset in these cases.
- `SerializeGraph` is a review-only C++ entry for a bare stack graph. It does not turn a
  stack into a private module. `ReadScriptGraph` inspects a single script with an explicit owner.

The inspection regression is `DreamFX.Native.Graphs.InspectOriginal`.

## Restoring a single fresh script

The C++ entry `RestoreScriptGraph` takes an empty `UNiagaraScript` and a full script document.
A graph and a high-level `Body` are mutually exclusive. The v1 reader reconstructs Input,
Parameter Map Get, Custom HLSL, Parameter Map Set and Output nodes. `canRestore` states
eligibility for an attempted restore only. The command still validates the schema and
wire symmetry, checks Niagara's connection rules, compiles, verifies synchronization and
compares the graph after compilation. A failed candidate must be discarded. No package
is saved by this entry point. Ordinary module generation remains unchanged.

`DreamFX.Native.Graphs.Vortex` checks unknown nodes, a broken wire, conflicting source
forms, recovery, the native input default and native wire counts.
