# Niagara Data Channels

The native editor service accepts JSON requests on the game thread. This service is separate
from DreamFXLang builds. A channel declaration belongs to its caller and does not adopt a
system, change its source or grant permission to overwrite an asset.

## Check a schema

Send `{"action":"channelSchema"}` to check the compiled API, the Niagara enable switch and
the reflected property layout. When channel headers are unavailable, the capability query
returns `available: false` and a reason. Other actions fail. The implementation targets UE 5.8.

Use `{"action":"channelRead","asset":"/Game/FX/NDC_Hit"}` to inspect a mounted package.
Use a package name alone. The service reads the current loaded asset when available and
rejects missing, redirected and wrong-class targets. It reports the native class, ordered
fields, native type paths, variable and channel versions, previous-frame retention, tick
order, layout validity and dirty state. Unsupported channel variants and fields appear in
`gaps`. Reading these facts does not make custom settings or channel subclasses writable.

## Preview one new Global channel

```json
{
  "action": "channelPreview",
  "target": "/Game/FX/NDC_Hit",
  "channelType": "Global",
  "fields": [
    {"name":"HitId","type":"int"},
    {"name":"Strength","type":"float"},
    {"name":"Active","type":"bool"},
    {"name":"Origin","type":"position"},
    {"name":"Velocity","type":"vector"}
  ]
}
```

Use 1 to 64 fields. Each field has exactly a name and type. Names are ASCII identifiers
up to 128 characters, unique as Unreal names, excluding `None`. Use the same rules for the
asset name. Only new packages under `/Game/` are eligible. Loaded, registered or existing
packages block the preview. The response echoes the ordered declaration with a `previewId`
derived from the project, package and typed fields. No package is created.

Run `DreamFX.Native.Channel.SchemaAndPreview` to exercise schema discovery, preview,
invalid declarations and recovery.
