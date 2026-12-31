---
title: Measuring large source reads
description: Generate a repeatable three-emitter system and compare outline pages with a complete same-session read.
---

# Measure a large system (S05)

Run these commands from the plugin checkout with Python 3.9 or later. The tool uses the
standard library and never starts Unreal. The offline test uses synthetic responses.

```powershell
python -B Tests/Tools/test_native_s05.py
python -B Tests/Tools/native_s05.py generate <DisposableHost>/DreamSource/FX/NativeS05
```

Use a new source directory and an unused `/Game/NativeS05` package prefix in an
[isolated host](../../Tools/TestHost/README.md). Close the editor before generating or
building. The generator refuses an existing directory. It reuses the module calls from
the [cheat sheet](../cheatsheet.md). The shared emitter supplies both a parent emitter
and a local copy. The child overrides `SparkSpeed` and adds a third emitter, `Sparks`,
with a 512-term alpha ramp in one HLSL expression. Record the source and HLSL sizes
printed by the generator alongside the tested commit.

1. With the editor closed, build `NS_S05Parent.dfs` and then `NS_S05Child.dfs` with
   [the driver](headless-compilation.md) using `-Force`. Record their separate times,
   UE calls, package changes and diagnostics. Stop on a safety refusal. For an incremental
   measurement, change only the child speed and record which packages changed.
2. Open that host. Use the same editor session and unchanged source buffer to request
   a root outline of the child and a complete root `readScope`. Save the exact UTF-8
   outline request, outline response and complete response under unique names. Each
   response may be a payload or a Bridge envelope containing a single scope payload.
   Keep the serialization consistent. For a multipage outline repeat the measurement
   with each new request and response until `nextOffset` disappears.
3. Measure each page, keeping cold and warm runs separate.

```powershell
python -B Tests/Tools/native_s05.py measure request.json outline.json scope.json
```

The budget applies to the entire supplied outline file, including any envelope, BOM,
whitespace and non-ASCII text. The default is 16,384 bytes. Use `--budget N` to measure
another limit. Exit 1 means the page exceeded the budget. Exit 2 means invalid inputs,
a mismatched revision, a failed response or a missing complete expression. Exit 0
only confirms the size and content checks for that page. Time the UE calls separately.

For conflict tests, edit one input at a time after reading. Try a dirty buffer, a
parent default, the shared emitter and an editor reconnect. Record the rejection of the
old edit, confirm no second writer changed the files, then reread and preview again.
Keep the original responses as evidence. The byte counter cannot establish conflict
handling, compilation, rendered output or package safety.

## Check the entire DreamMCP response

Keep the original UTF-8 bodies from a single read-only session. Save the root
`read-scope` request and completed job as `full.request.json` and
`full.response.json`. Save each root `outline` request and completed job as
`outline0.request.json`, `outline0.response.json`, then `outline1.*` and so on.
Use the response to the final job poll. Do not include headers or credentials.
Keep the response bodies byte-for-byte. Do not pretty-print or unwrap them.

```powershell
python -B Tests/Tools/native_s05.py jobs <directory>
```

This check rejects broken continuations, duplicate rows, incomplete roots, mismatched
request IDs or revisions and pages above 16,384 bytes. The full read is allowed to
exceed that budget. An outline reduces response size per call. Paging still makes
the editor resolve and fingerprint its input for every page.
