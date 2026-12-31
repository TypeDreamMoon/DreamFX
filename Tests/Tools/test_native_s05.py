"""Offline tests for the S05 source generator and captured response checks."""
import json
from pathlib import Path
import tempfile
import unittest

import native_s05 as s05


class SourceTests(unittest.TestCase):
    def setUp(self):
        scratch = Path(__file__).resolve().parents[2] / ".tmp"
        scratch.mkdir(exist_ok=True)
        work = tempfile.TemporaryDirectory(dir=scratch)
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.files = self.root / "family"
        self.result = s05.generate(self.files)
        self.child = (self.files / "NS_S05Child.dfs").read_text(encoding="utf-8")

    def test_reproducible_sources_and_no_overwrite(self):
        self.assertGreater(self.result["hlslBytes"], s05.BUDGET)
        self.assertIn('Parent="NS_S05Parent.dfs"', self.child)
        self.assertIn("Emitter Sparks", self.child)
        self.assertIn(s05.expression(), self.child)
        other = self.root / "second"
        self.assertEqual(self.result, s05.generate(other))
        for source in self.files.iterdir():
            self.assertEqual(source.read_bytes(), (other / source.name).read_bytes())
            self.assertEqual(source.stat().st_size, self.result["sourceBytes"][source.name])
            if source.suffix == ".dfs":
                self.assertIn('from "E_S05Shared"', source.read_text(encoding="utf-8"))
        with self.assertRaises(FileExistsError):
            s05.generate(self.files)

    def capture(self, size=s05.BUDGET, revision="rev", ok=True, truncated=False):
        files = [self.root / name for name in ("request", "outline", "scope")]
        request = {"requestId": "1", "action": "outline"}
        page = {"scope": "/", "revision": "rev", "scopes": [{"name": "火花"}], "nextOffset": 1}
        outline = {"requestId": "1", "ok": ok, "outline": page}
        scope = {"scope": "/", "revision": revision, "text": self.child[:50] if truncated else self.child}
        for path, obj in zip(files, (request, outline, scope)):
            data = json.dumps(obj, ensure_ascii=False).encode("utf-8")
            path.write_bytes(data.ljust(size) if path == files[1] else data)
        return s05.measure(*files)

    def test_exact_wire_budget(self):
        exact = self.capture()
        self.assertEqual(exact["nextOffset"], 1)
        self.assertTrue(exact["withinBudget"])
        self.assertEqual(exact["outlineBytes"], 16384)
        self.assertGreater(exact["readScopeBytes"], exact["textBytes"])
        self.assertFalse(self.capture(size=16385)["withinBudget"])

    def test_reject_failed_short_and_stale_responses_then_recover(self):
        for bad in ({"ok": False}, {"revision": "new"}, {"truncated": True}):
            with self.assertRaises(ValueError):
                self.capture(**bad)
        self.assertTrue(self.capture()["withinBudget"])


if __name__ == "__main__":
    unittest.main()
