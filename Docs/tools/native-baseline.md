---
title: Native Niagara evidence
description: Verify UE automation logs and reports against discovered tests before attributing results to individual assets.
---

# Native Niagara evidence

## Audit one automation run

Use Python 3.9 or later from the plugin root. Keep the raw editor log from one
`Automation RunTests DreamFX` invocation, or the `index.json` exported with
`-ReportExportPath`. Retain the process exit code as a separate check.
The console summary from [ci.ps1](ci.md) omits the individual paths.

```powershell
python -B Tests/Tools/native_automation.py <RunDir>/Editor.log
python -B Tests/Tools/native_automation.py <RunDir>/index.json
python -B Tests/Tools/test_native_automation.py
```

Use one input at a time. The first two commands write JSON to stdout.
Exit 0 means every discovered path had a successful result and the counts agree.
Exit 1 covers a failed, skipped, inconclusive or incomplete run, including an
empty discovery list. Exit 2 indicates an input or schema error.

A log needs the discovery count, the list of full paths, one start before each
completion and a matching queue drain after the final result. The reader accepts
English result tokens and the Chinese success and failure tokens recorded by UE 5.7.
An unknown state stays inconclusive. A replacement with the same leaf name, a repeated
result or concatenated runs fail the audit. An exported report supplies its
own test list. The audit compares the individual states to the aggregate
counters. UE 5.8 excludes skipped tests from those counters, so inspect
`tests` for any skipped paths. Explicit skip messages can also downgrade an
apparent success. A test that returns early without reporting a skip cannot
be detected here. Review those assertions before using them as evidence.

The audit checks automation only. Keep the [full CI gate](ci.md), build,
interactive editor checks and [visual regression](visual-regression.md)
artifacts separate. Keep raw logs and reports outside version control.

## Record asset evidence

`Tests/Tools/native_samples.json` defines the nine families, input recipes,
expected facts, individual asset names and exact test bindings. Each asset
counts once per applicable check. Keep the two S07 control fixtures distinct
from the multiple-handler case. A synthetic source test does not establish that
the [large S05 family](native-s05.md) works. Unbound cells remain `not_run`.
Only bind a test after verifying that it exercises that input and assertion.
Bump `sampleVersion` when changing the inputs, assertions or denominators.
Version 4 adds the compiled S07 simulation stage order test to version 3's
four independent three-capture image checks. Null RHI runs cannot certify GPU
stage permutations, visual checks or renderer-dependent particle readback.
The Stateless test still covers reload on that host. S05 uses `kind: "outline"`
with an evidence directory of complete [local job responses](native-s05.md).

Save one UTF-8 JSON descriptor beside each raw run. Replace the example
metadata with the tested checkout, host template revision or content fingerprint,
actual engine build, enabled plugins and observed [backend](../generation/engines.md).
Use a host-specific directory and preserve every failed attempt independently.

```json
{
  "sampleVersion": 4,
  "engine": "5.8.4",
  "build": "58902052",
  "distribution": "installed",
  "pluginCommit": "abcdef0",
  "host": "DreamFXTestHost",
  "hostRevision": "template-1",
  "backend": "reflection",
  "plugins": ["DreamFX", "Niagara", "SQLiteCore"],
  "platform": "Win64",
  "rhi": "NullRHI",
  "gpu": "none",
  "exitCode": 0,
  "evidence": "Editor.log"
}
```

Use `source` for a source build, including build `"0"` when the engine reports
that value. Engine version, build and forced RHI are checked against the raw
log when present. Other metadata is declared by the operator. Keep records
for each engine, backend, RHI and commit separate. Report the device for a
rendering RHI. If the optional S03 script is available, use `"kind": "gpu"`
with its complete D3D12 transcript and exit code. The audit requires all eleven
case signatures in order and a single final `S03: OK` line. The package hash and
write time must stay unchanged during both groups of rejected writes. This run
covers compilation, translation, the shader map and recovery. Use rendered frame
comparisons to assess appearance.

### Verify a rendered sample

For `S03.smoke`, `S04.mesh`, `S04.combo` or `S08.mixed`, use the directory
containing the original `reference`, `replay` and `current` captures. Each needs
its own `capture.json` and PNGs. Record the two distinct asset paths and planned
frame count. The combo also needs DreamShader in the enabled plugins. For example,
replace the corresponding fields in the descriptor above with these values.

```json
{
  "kind": "visual",
  "sample": "S08.mixed",
  "referenceAsset": "/Game/DreamFXStateless/NS_First",
  "candidateAsset": "/Game/DreamFXStateless/NS_Second",
  "frameCount": 48,
  "rhi": "D3D12",
  "gpu": "<exact graphics device from the capture>",
  "evidence": "MixedFrames"
}
```

Run `python -B Tests/Tools/native_baseline.py run.json --require S08.mixed/visual`.
This mode uses Pillow and NumPy to reread the raw pixels with the fixed
[visual regression defaults](visual-regression.md). Changing an HTML verdict
or increasing a local preview tolerance cannot change the result. A frozen or
inconsistent baseline prevents a pass. A matching image establishes only the
rendered sample, independently of the reload and particle tests.

### Retain observations

Optional arrays preserve local observations. For example, add these fields to
a descriptor when investigating an incomplete capture. The tool accepts
negative observations only. A manual note cannot turn a cell green.

```json
{
  "gaps": [
    {"cell": "S04.combo/visual", "status": "inconclusive", "reason": "Reference replays differ"}
  ],
  "measurements": [
    {"operation": "S05.child outline", "mode": "cold", "textBytes": 8200,
     "ueCalls": 1, "elapsedMs": 5.5, "packages": [], "sourceRanges": []}
  ]
}
```

Log separate `cold` and `warm` observations for full and incremental builds,
reads and edits. Record touched packages and exact changed file ranges.
Use `fail`, `inconclusive`, `unsupported`, `skipped` or `not_run` for gaps,
in decreasing order of precedence. Keep all reasons for the same asset.
Missing required plugins yield `unsupported`. Retain the raw failure sample,
logs and any associated frames next to the descriptor.

```powershell
python -B Tests/Tools/native_baseline.py installed/run.json source/run.json
python -B Tests/Tools/native_baseline.py installed/run.json --require S01.reference/reload --require S01.reference/reExport
python -B -m unittest discover -s Tests/Tools -p "test_native_*.py"
```

The JSON output includes the manifest, then each run with its own evidence,
asset matrix and denominators by capability. Inspect `runs[].evidence.faults`
before interpreting results. A broken discovery list or nonzero process exit
invalidates positive evidence. The default command returns 1 while any cell is
pending or failed. A targeted gate returns 0 only when all nominated cells pass
on every supplied run and the underlying runs pass. Invalid inputs return 2.
Do not count a targeted pass as a full compatibility claim. Header availability,
packaging, live edits, cold rebuilds, runtime behavior and rendered frames each
need their own evidence.
