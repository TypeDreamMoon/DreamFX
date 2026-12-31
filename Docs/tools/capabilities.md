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
