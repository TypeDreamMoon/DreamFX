---
title: Engine and Niagara capability report
description: Inspect the selected DreamFX backend, Niagara reflection shapes, mounted content and graphics context without touching an asset.
---

## Read the running editor

Send `{"action":"capabilities"}` to the native action handler. The action needs no asset path.
Call it on the game thread outside a save or garbage collection. It looks up registered types
and invokes the same graph backend selector as module generation. The reflection selector
constructs a temporary graph and node in the transient package to check the dynamic add pin.
It does not generate an asset, load a user package, open an editor or save anything.

A successful response means the inventory ran. Read these version 1 fields separately.

| Field | Evidence |
| --- | --- |
| `capabilityVersion`, `engineVersion`, `changelist`, `installedEngine`, `project`, `pluginVersion` | Running process and DreamFX descriptor. A source engine may report changelist zero. Record the tested Git commit separately. |
| `backend.edit` | Compiled adapter path, `external` or `compat`. `externalClassRegistered` is a separate runtime lookup of the engine class. |
| `backend.callShapes` | C++ call expressions accepted by the selected API, including default arguments. The probe never calls a mutator. `fastEditCompiled` is the build decision for the entire optional batch API. |
| `backend.graph` | `direct`, `reflection` or `degraded`. For a degraded backend inspect `graphReason`. A process started with `-DreamFXForceReflectionBackend` can use reflection even with `directGraphCompiled` set. |
| `reflection` | Named field checks for the system, graphs, events, Stateless emitters, parameter collections and data channels. Each shows owner path, field, expected and actual type, and status. |
| `enabledPlugins`, `contentPlugins` | Sorted enabled names. Content entries separately record descriptor version, mount point and whether that mount is registered. An enabled plugin alone cannot establish that a referenced asset exists. |
| `platform`, `commandlet`, `rhi`, `gpu`, `nullRhi`, `renderContext` | Actual process environment. A graphics context only indicates rendering prerequisites. A Null RHI or absent RHI cannot satisfy them. |
| `validation` | Every stage starts at `notRun`. Use separate run results for editing, cold reconstruction, compilation, GPU shader maps, rendering, automation, packaging and target runtime. |

A field can be `match`, `ownerUnavailable`, `fieldMissing` or `shapeMismatch`. An unavailable owner
may belong to a module that has not registered its types. A match checks the reflected shape,
including container element types. Neither a match nor the `editFlag` grants permission to edit.
Keep the normal review and [rebuild protections](build-safety.md) in place.

Run `DreamFX.Native.Capabilities` in a test host to check rejection and recovery, package state,
the selected backend, plugin counts, key field shapes and validation labels. Repeat on both
[engine backends](../generation/engines.md) and on the actual graphics host used for a capture.

## Inspect local engine installations offline

From the DreamFX checkout run the Python 3 standard-library tool with one or more explicit
installation roots. Both an installation and its `Engine` directory are valid inputs. Use
`--dumpbin` with an absolute path to a trusted MSVC executable to also inspect the Win64
NiagaraEditor DLL exports. Omit that option for a source and module inventory only.

```powershell
python -B Tools/Inspect-DreamFXEngines.py '<UE5.8>' '<SourceEngine>' '<UE5.9>' --dumpbin '<MSVC>/bin/Hostx64/x64/dumpbin.exe'
python -B Tests/Tools/test_engine_inventory.py
```

The command prints one JSON document to stdout in input order. It reads local files without
starting Unreal, building a host or changing the engine. `pluginCheckout` names the Git HEAD
of this checkout when available. It cannot establish which revision produced an existing DLL
or whether there were local edits. Keep the build and test logs for the exact tested checkout.
Root labels are directory names. Use input order to distinguish two roots with the same name.

* `layout: present` means the checked files and Win64 module metadata were found. The tool
  reads version numbers from `Build.version`, checks selected Niagara and editor dependencies,
  and compares the engine and Niagara `UnrealEditor.modules` IDs. A missing installation
  marker alone cannot identify a complete source build.
* `source` reports declaration patterns, including private MapGet and MapSet nodes and the
  old and new Data Channel asset headers. An internal Stateless header is only a location.
  Compiler conditionals, module visibility and build overrides require a real build.
* `editorExports` reports selected decorated function names and overload tokens. Without
  `--dumpbin` it stays `notRun`. An inspection failure is reported as `unavailable`.
  A matching export still needs the correct import library, ABI and link test.
* Exit 0 means every requested layout satisfied the checks. Exit 1 retains all rows and
  identifies incomplete layouts or failed inspections under `issues`. Invalid arguments
  return 2. Every offline row leaves `validation` at `notRun`.

### Local layout observations

The following are offline observations with Win64 export inspection. The version range is
the inventory scope. No row counts toward automation or release coverage.

| Root or recorded version | Layout findings |
| --- | --- |
| 5.3 and 5.4 directory labels | Missing version file, editor and required sources. Versions unconfirmed. |
| 5.5.4 | Missing DataHierarchyEditor rules, header and module. The external edit fallback alone cannot supply them. |
| 5.6.1 and 5.7.4 | Compat candidates. The Data Channel asset declaration moved from NiagaraDataChannelPublic.h to NiagaraDataChannelAsset.h between these installations. |
| 5.8.4 installed | Basic external edit exports present. Optional direct HLSL and batch exports absent. |
| 5.8.4 source | Basic and batch exports, direct graph declarations and selected direct graph exports present. |
| 5.9.0 installed | Basic external edit exports present. Optional direct HLSL and batch exports absent. |

For the separate editor probes and limits of each release, see
[engine checks](../generation/engines.md). The inventory remains an offline record
even when that installation also ran a successful editor test.

For each build record the plugin commit and local changes, sample version, runtime report,
number of executed cases, failures and skips with reasons, and the matching logs and frames.
Keep installation checks, link success, editing, rendering and target-device results separate.
