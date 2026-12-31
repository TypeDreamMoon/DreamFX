"""Offline tests for UE Automation log and index evidence."""
import json
from pathlib import Path
import tempfile
import unittest

from native_automation import audit


class AutomationTests(unittest.TestCase):
    def setUp(self):
        scratch = Path(__file__).resolve().parents[2] / ".tmp"
        scratch.mkdir(exist_ok=True)
        work = tempfile.TemporaryDirectory(dir=scratch)
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)

    def parse(self, text):
        path = self.root / "RunTests.log"
        path.write_text(text, encoding="utf-8-sig")
        return audit(path)

    def index(self, **fields):
        path = self.root / "index.json"
        report = dict(succeeded=1, succeededWithWarnings=0, failed=0, inProcess=0, notRun=0,
                      tests=[dict(fullTestPath="DreamFX.A", state="Success")])
        report.update(fields)
        path.write_text(json.dumps(report), encoding="utf-8")
        return audit(path)

    def test_discovered_paths_are_not_leaf_names(self):
        result = self.parse(LOG)
        self.assertEqual(result["completed"], 2)
        self.assertTrue(result["allPassed"])
        self.assertEqual(set(result["tests"]), {"DreamFX.A.Read", "DreamFX.B.Read"})

    def test_replaced_duplicate_and_cut_off_results_fail(self):
        for bad in (LOG.replace("Path={DreamFX.A.Read}", "Path={DreamFX.B.Read}"),
                    LOG.replace("Path={DreamFX.A.Read}", "Path={DreamFX.X.Read}"),
                    LOG.replace("Test Completed.", "Truncated.", 1), LOG + LOG,
                    LOG.split("...Automation")[0], "ci: OK"):
            self.assertFalse(self.parse(bad)["allPassed"])
        missing = self.parse(LOG.replace("Test Completed.", "Truncated.", 1))
        self.assertEqual(missing["completed"], 1)
        self.assertIn("missing completion for DreamFX.A.Read", missing["faults"])
        self.assertTrue(self.parse(LOG)["allPassed"])

    def test_localized_results_and_start_order(self):
        localized = LOG.replace("{Success}", "{成功}")
        self.assertTrue(self.parse(localized)["allPassed"])
        failed = self.parse(localized.replace("{成功}", "{失败}", 1))
        self.assertEqual(failed["counts"], {"pass": 1, "fail": 1})
        self.assertFalse(failed["allPassed"])
        queue = LOG.splitlines()[-1]
        for bad in (LOG.replace("Test Started.", "Truncated.", 1),
                    LOG.replace("Display: Test Completed.", "Error: Test Completed.", 1),
                    LOG.replace(queue, "").replace("LogAutomationController:", queue + "\nLogAutomationController:", 1),
                    LOG + "LogAutomationController: Warning: Skipped comparison\n"):
            self.assertFalse(self.parse(bad)["allPassed"])

    def test_skip_and_failure_reasons(self):
        for state in ("Skipped", "Fail", "NotRun", "Unknown"):
            self.assertFalse(self.parse(LOG.replace("{Success}", "{" + state + "}", 1))["allPassed"])
        messages = "LogAutomationController: Warning: Skipped because no RHI\n"
        result = self.parse(LOG.replace("LogAutomationController: EndEvents", messages + "LogAutomationController: EndEvents"))
        self.assertFalse(result["allPassed"])
        self.assertEqual(result["tests"]["DreamFX.A.Read"]["status"], "inconclusive")
        self.assertIn("Skipped because no RHI", result["tests"]["DreamFX.A.Read"]["reasons"])

    def test_report_counters_events_and_nonterminal_states(self):
        self.assertTrue(self.index()["allPassed"])
        self.assertFalse(self.index(inProcess=1)["allPassed"])
        success = dict(fullTestPath="DreamFX.A", state="Success")
        self.assertFalse(self.index(tests=[success, success], succeeded=2)["allPassed"])
        for state in ("Skipped", "InProcess", "NotRun", "Fail", "Unknown"):
            report = self.index(tests=[success, dict(fullTestPath="DreamFX.B", state=state)])
            self.assertFalse(report["allPassed"])
            if state == "Skipped":
                self.assertEqual(report["faults"], [])
                self.assertEqual(report["completed"], 1)
        broken = dict(success, entries=[dict(event=dict(type="Error", message="compile error"))])
        self.assertFalse(self.index(tests=[broken])["allPassed"])
        self.assertTrue(self.index()["allPassed"])


LOG = """[2026.01.01-08.15.55:000][134]LogAutomationCommandLine: Display: Found 2 automation tests based on 'DreamFX'
[134]LogAutomationCommandLine: Display: \tDreamFX.A.Read
[134]LogAutomationCommandLine: Display: \tDreamFX.B.Read
[135]LogAutomationController: Display: Test Started. Name={Read} Path={DreamFX.A.Read}
[136]LogAutomationController: Display: Test Completed. Result={Success} Name={Read} Path={DreamFX.A.Read}
LogAutomationController: BeginEvents: DreamFX.A.Read
LogAutomationController: EndEvents: DreamFX.A.Read
LogAutomationController: Display: Test Started. Name={Read} Path={DreamFX.B.Read}
LogAutomationController: Display: Test Completed. Result={Success} Name={Read} Path={DreamFX.B.Read}
LogAutomationCommandLine: Display: ...Automation Test Queue Empty 2 tests performed.
"""


if __name__ == "__main__":
    unittest.main()
