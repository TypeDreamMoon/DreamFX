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

## Persist a writer and reader as Niagara modules

Use a clean Global channel saved on disk. Supply its declared schema, a fixed typed
record and separate new module destinations under `/Game/`.

```json
{
  "action": "channelPairPreview",
  "asset": "/Game/FX/NDC_Hit",
  "writerTarget": "/Game/FX/NM_WriteHit",
  "readerTarget": "/Game/FX/NM_ReadHit",
  "channelType": "Global",
  "fields": [
    {"name":"HitId","type":"int"},
    {"name":"Strength","type":"float"},
    {"name":"Active","type":"bool"},
    {"name":"Origin","type":"position"},
    {"name":"Velocity","type":"vector"}
  ],
  "payload": {
    "HitId": 37, "Strength": 2.625, "Active": true,
    "Origin": [1,2.5,3.75], "Velocity": [-1,-2.5,-3.75]
  }
}
```

The preview compiles transient Particle Spawn modules. It binds the returned `previewId`
to both paths, the ordered schema, the native channel version, the channel file digest
and the simulation literals. Supply the same request with `action` changed to
`channelPairCreate` and that identifier in `previewId`. The optional `expectedVersion`
pins the original channel as well. Avoid the reserved field names Emit, Index, Add and
Success. Niagara simulation floats and triples use float32. The writer checks that
Niagara's serialized pin defaults preserve those simulation values.

The writer uses the owned Data Channel Write interface to publish one fixed record at
index zero to game and CPU consumers. Run it for one CPU particle. The reader uses an
owned Data Channel Read interface for the same channel and reads index zero in the
current frame. Schedule it after the writer publishes. It outputs `Particles.DFX_<field>`.
The two status attributes are `Particles.DFXSent` and `Particles.DFXReceived`.

Both paths and both module graphs must pass preflight before either is published. The
writer is saved and independently reloaded first, then the reader. Each `packages`
entry reports its role, target, stage, `saved` and `reloaded`. A failure stops subsequent
work and retains published files and any reported staging file for inspection. For a
partial save, inspect those files and choose two new targets before creating another
pair. The service never rewrites a consumer or its channel.

Use `channelPairVerify` with the same declaration to load and compile independent disk
instances again. Verification checks typed function signatures, channel ownership,
parameter map wiring and literal values. Set `"execute": false` explicitly to request
only these graph checks on a headless host. That response reports `graphsVerified` as true
and `executed` as false, with no particle readback.

By default verification also runs the reloaded modules in two
separate transient CPU systems in one private preview world. Each system uses Niagara's
EmitterState and SpawnBurst_Instantaneous modules to spawn exactly one particle. The
writer must report success and publish one record. The game-side observer only counts
records. Verification reads the second particle's status and typed attributes directly
from its CPU data set. A successful run returns `executed`, `transport: "particleCPU"`,
`records` and `received`. The single-step simulation requires a Global channel without
enforced tick ordering. Missing runtime support fails verification. Creation itself
checks persistence and compilation only.

Run `DreamFX.Native.Channel.PersistentPair` to exercise missing dependencies, retyped
fields, target conflicts, cold reload and the refusal to run particles on Null RHI.
Run `DreamFX.Native.Channel.ParticleCPU` on a rendering host for the actual particle
transfer. For a D3D12 commandlet, use `-d3d12 -AllowCommandletRendering -RenderOffscreen`
without `-NullRHI`. Niagara requires a rendering-capable host even for this CPU simulation.
The harness resolves the burst count through the module schema and requires a unique
non-static integer input.
