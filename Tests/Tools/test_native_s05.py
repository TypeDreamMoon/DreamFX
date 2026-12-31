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

    def test_http_budget_includes_the_envelope_and_all_continuations(self):
        source = "DreamSource/FX/NativeS05/NS_S05Child.dfs"
        def save(name, args, **values):
            request = dict(id=name, action="read-scope" if name == "full" else "outline", args=dict(source=source, **args))
            data = dict(ok=True, requestId=name, native=dict(revision="abc", scope="/", source=source, **values))
            response = dict(state="done", result=dict(ok=True, data=data))
            (self.root / f"{name}.request.json").write_text(json.dumps(request), encoding="utf8")
            (self.root / f"{name}.response.json").write_text(json.dumps(response), encoding="utf8")
        save("full", {"scope": "/"}, text=self.child)
        row = dict(scope="/", revision="abc")
        save("outline0", {}, offset=0, total=2, scopes=[row], nextOffset=1)
        with self.assertRaises(ValueError):
            s05.audit_jobs(self.root)
        save("outline1", {"offset": 1}, offset=1, total=2, scopes=[row])
        with self.assertRaises(ValueError):
            s05.audit_jobs(self.root)
        row["scope"] = "/emitter/A"
        save("outline1", {"offset": 1}, offset=1, total=2, scopes=[row])
        self.assertTrue(s05.audit_jobs(self.root)["withinBudget"])
        path = self.root / "outline1.response.json"
        path.write_bytes(path.read_bytes().ljust(s05.BUDGET + 1))
        self.assertFalse(s05.audit_jobs(self.root)["withinBudget"])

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
