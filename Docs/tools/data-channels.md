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

## Create and verify

Review the preview, keep the target, type and ordered fields unchanged, switch the action
to `channelCreate` and add the returned `previewId`. A changed declaration or occupied
destination requires another review. Creation uses Niagara's default Global transfer
settings. The declaration covers the field schema only. It cannot clone non-default
transfer settings or subclass behavior. The service reports these differences in
`gaps`. Preview and creation reject unsupported declaration properties, including
transfer settings.

The editor builds a fresh owned channel, requests a native layout refresh, then stages
a single package under `Saved/DreamFX/Channels/`. It moves the package without replacement
and loads the resulting file through an independent linker instance. Verification compares
the ordered fields, native types, channel version and transfer settings. The temporary
instance never replaces a live object. The UE 5.8 variable serializer persists the name and
type handle. Treat `nativeFields[].sessionVersion` as session-local.

Inspect both `saved` and `reloaded`. A failed move retains the staged file for inspection.
If verification fails after the move, the saved package remains at the target. Inspect it
before selecting a fresh target. No rollback deletes an existing asset. Run
`DreamFX.Native.Channel.CreateReload` for the review, save, reload and collision tests.

## Send and receive a typed record

Use the expected consumer schema, including order, when probing an existing asset.
That lets the service catch a renamed field or a type change before sending any data.
To pin the native revision as well, pass the last `channelRead` response's
`channelVersion` as `expectedVersion`. A mismatch also blocks the probe.

```json
{
  "action": "channelProbe",
  "asset": "/Game/FX/NDC_Hit",
  "channelType": "Global",
  "fields": [
    {"name":"HitId","type":"int"},
    {"name":"Strength","type":"float"},
    {"name":"Active","type":"bool"},
    {"name":"Origin","type":"position"},
    {"name":"Velocity","type":"vector"}
  ],
  "payload": {
    "HitId": -17, "Strength": 2.625, "Active": true,
    "Origin": [50000000.125,-100.5,7.75], "Velocity": [-1.5,2.5,3.5]
  }
}
```

Each field requires one JSON value of the declared type. Integers must fit signed int32.
Numeric strings, fractional integers, non-finite values and extra keys are rejected.
Both positions and vectors use three finite numbers, but use distinct native accessors.
Game-side Niagara floats use double precision.

The probe creates a native writer and reader in a private preview world. It checks for an
empty reader, writes one game-visible record, ticks the channel handler and reads the
current frame. A successful response includes `transport` set to `game`, `records` set to
one and `received` with every independently read value. The probe does not publish to
a running game or persist consumer graphs. It covers game-side Niagara communication.
CPU particle consumers, GPU simulation, visual output and cross-frame timing remain
outside this check. Run `DreamFX.Native.Channel.TypedPayload` for two distinct records
in separate worlds after missing, renamed, retyped and malformed input failures.
