"""Per-asset accounting and engine evidence regressions. No engine required."""
import json
from pathlib import Path
import tempfile
import unittest

from native_baseline import load_manifest, summarize


class MatrixTests(unittest.TestCase):
    def setUp(self):
        scratch = Path(__file__).resolve().parents[2] / ".tmp"
        scratch.mkdir(exist_ok=True)
        work = tempfile.TemporaryDirectory(dir=scratch)
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.manifest, self.cells = load_manifest()
        self.file = self.root / "editor.log"
        self.file.write_text(LOG, encoding="utf-8")

    def check(self, require=(), **changes):
        run = dict(sampleVersion=self.manifest["sampleVersion"], engine="5.8.4", build="123", distribution="installed",
                   pluginCommit="ab1cd23", host="Host", hostRevision="template1", backend="reflection",
                   plugins=["DreamFX", "Niagara"], rhi="NullRHI", gpu="none", platform="Win64",
                   exitCode=0, evidence="editor.log")
        run.update(changes)
        descriptor = self.root / "run.json"
        descriptor.write_text(json.dumps(run), encoding="utf-8")
        return summarize(descriptor, self.manifest, self.cells, require)

    def test_incomplete_matrix_fails_without_a_targeted_gate(self):
        result = self.check()
        self.assertFalse(result["accepted"])
        self.assertEqual(result["totals"]["read"]["denominator"], 20)
        self.assertEqual(result["totals"]["read"]["pass"], 2)
        self.assertEqual(result["totals"]["runtime"]["pass"], 0)
        self.assertEqual(result["totals"]["gpuShaderMap"]["pass"], 0)
        self.assertEqual(result["matrix"]["S04.combo/read"]["status"], "unsupported")
        self.assertEqual(result["matrix"]["S06.privateGraphs/reload"]["status"], "not_run")
        self.assertTrue(self.check(["S01.reference/read"])["accepted"])
        self.assertFalse(self.check(["S01.reference/runtime"])["accepted"])

    def test_three_gaps_one_asset_preserves_all_reasons(self):
        key = "S01.reference/read"
        gaps = [dict(cell=key, status="fail", reason=s) for s in ("reference", "type", "path")]
        result = self.check([key], gaps=gaps)
        self.assertEqual(result["totals"]["read"]["fail"], 1)
        self.assertEqual(result["totals"]["read"]["denominator"], 20)
        self.assertEqual(result["matrix"][key]["reasons"], ["reference", "type", "path"])
        self.assertFalse(result["accepted"])
        with self.assertRaises(ValueError):
            self.check(gaps=[dict(cell=key, status="pass", reason="unverified")])
        self.assertTrue(self.check([key])["accepted"])

    def test_manifest_version_host_conflicts_and_truncated_log(self):
        key = "S01.reference/reload"
        for bad in (dict(sampleVersion=0), dict(backend=""), dict(rhi="D3D12"), dict(build="0"),
                    dict(engine="5.9.0"), dict(pluginCommit="main"), dict(exitCode=False)):
            with self.assertRaises(ValueError):
                self.check(**bad)
        self.assertFalse(self.check([key], exitCode=1)["accepted"])
        self.file.write_text(LOG.split("...Automation")[0], encoding="utf-8")
        result = self.check([key])
        self.assertFalse(result["accepted"])
        self.assertEqual(result["matrix"][key]["status"], "inconclusive")

    def test_stage_reorder_requires_real_shader_map_context(self):
        key = "S07.stages/gpuShaderMap"
        log = LOG.replace("DreamFX.Native.Settings.EffectTypeRoundTrip", "DreamFX.Reorder.StageShaderMap")
        self.file.write_text(log, encoding="utf-8")
        self.assertEqual(self.check([key])["matrix"][key]["status"], "not_run")
        self.file.write_text(log.replace("-nullrhi", "-d3d12"), encoding="utf-8")
        self.assertFalse(self.check([key], rhi="D3D12")["accepted"])
        report = self.check([key, "S07.stages/edit"], rhi="D3D12", gpu="fixture GPU")
        self.assertTrue(report["accepted"])
        self.assertEqual(report["matrix"]["S07.stages/visual"]["status"], "not_run")
        self.assertEqual(report["matrix"]["S07.stages/runtime"]["status"], "not_run")

    def test_gpu_needs_d3d12_terminal_line_and_zero_exit(self):
        keys = ["S03.smoke/gpuShaderMap", "S03.smoke/gpuRecovery"]
        self.file.write_text("S03: OK\n", encoding="utf-8")
        with self.assertRaises(ValueError):
            self.check(keys, kind="gpu")
        args = dict(kind="gpu", rhi="D3D12", gpu="test GPU")
        self.assertFalse(self.check(keys, exitCode=1, **args)["accepted"])
        cases = ("Good", "Unchanged", "Bad1", "Bad2", "Changed", "WarmOriginal",
                 "Recovered", "StrictNull", "Cpu", "Disabled", "OrdinaryNull")
        checks = [f"S03 {name} checked {'A' * 64}/{1 if index < 6 else 2}"
                  for index, name in enumerate(cases)]
        transcript = "\n".join([*checks, "S03: OK"]) + "\n"
        for bad in ("S03: OK\n", transcript + "interrupted", transcript + "S03: OK\n",
                    transcript.replace(checks[3], ""), transcript.replace(checks[1], checks[2]),
                    transcript.replace(checks[4], checks[4][:-1] + "9"),
                    transcript.replace(checks[7], checks[7].replace("A" * 64, "B" * 64))):
            self.file.write_text(bad, encoding="utf-8")
            self.assertFalse(self.check(keys, **args)["accepted"])
        self.file.write_text(transcript, encoding="utf-8")
        self.assertFalse(self.check(keys, exitCode=1, **args)["accepted"])
        result = self.check(keys, **args)
        self.assertTrue(result["accepted"])
        self.assertEqual(result["totals"]["visual"]["pass"], 0)

    def test_separate_runs_and_cold_warm_measurements(self):
        measurements = [dict(operation="outline", mode=mode, elapsedMs=0.5, textBytes=400,
                             ueCalls=1, packages=[], sourceRanges=[]) for mode in ("cold", "warm")]
        first = self.check(measurements=measurements)
        second = self.check(distribution="source", backend="direct")
        self.assertEqual(first["run"]["measurements"], measurements)
        self.assertEqual(first["run"]["backend"], "reflection")
        self.assertEqual(second["run"]["backend"], "direct")
        self.assertNotIn("measurements", second["run"])
        with self.assertRaises(ValueError):
            self.check(measurements=[dict(measurements[0], ueCalls=-1)])


LOG = """LogInit: Engine Version: 5.8.4-123+UE5
LogInit: Command Line: -nullrhi -unattended
LogAutomationCommandLine: Display: Found 1 automation tests based on 'DreamFX'
LogAutomationCommandLine: Display: DreamFX.Native.Settings.EffectTypeRoundTrip
LogAutomationController: Display: Test Started. Name={EffectTypeRoundTrip} Path={DreamFX.Native.Settings.EffectTypeRoundTrip}
LogAutomationController: Display: Test Completed. Result={Success} Name={EffectTypeRoundTrip} Path={DreamFX.Native.Settings.EffectTypeRoundTrip}
LogAutomationCommandLine: Display: ...Automation Test Queue Empty 1 tests performed.
"""


if __name__ == "__main__":
    unittest.main()
