# Native lightweight emitters

The editor action `stateless` reads native emitter handles in system order. The operation runs on the editor game thread.
A normal DreamFXLang export still reports [DFX8017](../diagnostics/DFX8xxx.md#dfx8017) for lightweight emitters.
Inspecting a system never adopts it or changes its source.

```json
{"action":"stateless","operation":"schema"}
```

The response gives the running engine version, the available reflected field types, and separate
`inspect`, `create` and `canReplace` capabilities. A missing native type stays absent from `types`.

```json
{"action":"stateless","operation":"inspect","asset":"/Game/FX/NS_Sparks.NS_Sparks"}
```

Use the exact object path. The reader reports the package dirty flag and the
`name`, `id`, `mode` and `enabled` state of each handle. A lightweight row adds the template,
bounds, seed, feature mask, emitter state, platforms, scalability overrides, ordered spawn records,
modules and renderers. Entries retain disabled settings. Fields carry native types and inspection
text, with a separate `mode` for distribution structs. Text is for review only.
Missing or malformed native members are listed in the row's `gaps`. A successful read alone
does not establish that a source can rebuild the system or that it renders.

Run `DreamFX.Native.Stateless.Discovery` to check schema discovery and the missing-target guard.
