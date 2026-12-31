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

A log needs the discovery count, the list of full paths, completion lines and
the matching queue drain. A replacement with the same leaf name, a repeated
result or concatenated runs fail the audit. An exported report supplies its
own test list. The audit compares the individual states to the aggregate
counters. UE 5.8 excludes skipped tests from those counters, so inspect
`tests` for any skipped paths. Explicit skip messages can also downgrade an
apparent success. A test that returns early without reporting a skip cannot
be detected here. Review those assertions before using them as evidence.

The audit checks automation only. Keep the [full CI gate](ci.md), build,
interactive editor checks and [visual regression](visual-regression.md)
artifacts separate. Keep raw logs and reports outside version control.
