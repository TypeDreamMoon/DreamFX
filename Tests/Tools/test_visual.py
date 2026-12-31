"""Small real PNGs exercise the same manifest/threshold path as the RHI captures."""
import json
from pathlib import Path
import sys
import shutil
import subprocess
import tempfile
from types import SimpleNamespace
import unittest

from PIL import Image, ImageDraw

repo = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(repo / "Tools/Visual"))
import dfx_visual as visual
from native_baseline import load_manifest, summarize


class VisualTests(unittest.TestCase):
    def setUp(self):
        (repo / ".tmp").mkdir(exist_ok=True)
        root = tempfile.TemporaryDirectory(dir=repo / ".tmp")
        self.addCleanup(root.cleanup)
        self.root = Path(root.name)

    def make_run(self, name, offsets=(0, 2, 4), brightness=200, **overrides):
        run = self.root / name
        run.mkdir()
        frames = []
        for i, x in enumerate(offsets):
            image = Image.new("RGB", (256, 128), (16, 16, 24))
            if x is not None:
                ImageDraw.Draw(image).rectangle((100+x, 58, 107+x, 65), (brightness, 76, 230))
            file = f"frame_{i:04d}.png"
            frames.append(dict(index=i, file=file, time=(2*i+1)/30, blank=x is None))
            image.save(run / file)
        data = dict(version=1, ok=True, width=256, height=128, step=1/30, stride=2, warmup=0,
                    seed=22, center=[0,0,0], distance=600, yaw=180, pitch=0, fov=45,
                    background="101018", backgroundRgb=[16,16,24], asset="/Game/Test",
                    rhi="test", gpu="test", deterministic=True, frames=frames)
        data.update(overrides)
        (run / "capture.json").write_text(json.dumps(data), encoding="utf-8")
        return str(run)

    def run_case(self, expected, *args):
        out = self.root / "report"
        self.assertEqual(visual.main([*args, "--out", str(out)]), expected)
        if expected != 2:
            self.assertTrue((out / "index.html").is_file())
            return json.loads((out / "report.json").read_text(encoding="utf-8"))

    def test_preview_escapes_names_and_handles_gaps(self):
        run = self.make_run("特效 #1", (None, 5, None), asset="/Game/</script><button>")
        data = self.run_case(0, run)
        self.assertEqual(data["keyframes"], [0, 1, 2])
        self.assertEqual(data["frames"][1]["centroid"], [108.5, 61.5])
        self.assertIsNone(data["frames"][0]["bounds"])
        page = (self.root / "report/index.html").read_text(encoding="utf-8")
        self.assertNotIn("</script><button>", page)
        self.assertIn("%231", page)

    @unittest.skipUnless(shutil.which("ffmpeg") and shutil.which("ffprobe"), "FFmpeg tools unavailable")
    def test_video_at_captured_rate(self):
        data = self.run_case(0, self.make_run("movie % test"), "--video")
        clip = self.root / "report" / data["video"]
        result = subprocess.check_output(["ffprobe", "-v", "error", "-select_streams", "v:0",
                                          "-show_entries", "stream=nb_frames,r_frame_rate", "-of", "json", str(clip)])
        stream = json.loads(result)["streams"][0]
        self.assertEqual(stream["nb_frames"], "3")
        self.assertEqual(stream["r_frame_rate"], "15/1")

    def test_readonly_scores_match_rendered_control(self):
        a, a2, b = self.make_run("A"), self.make_run("A2"), self.make_run("B", brightness=201)
        files = sorted(self.root.rglob("*"))
        limits = SimpleNamespace(noise=6, max_mae=2, max_changed=.02, min_overlap=.97)
        check = visual.score_captures(visual.read_run(b), visual.read_run(a), visual.read_run(a2), limits)
        self.assertEqual(files, sorted(self.root.rglob("*")))
        report = self.run_case(0, b, "--baseline", a, "--control", a2)
        self.assertEqual(check["verdict"], report["verdict"])
        for row, written in zip(check["frames"], report["frames"]):
            self.assertEqual(row, {k: written[k] for k in row})

    def test_native_matrix_recomputes_frames_and_checks_attribution(self):
        base, candidate = "/Game/DreamFXStateless/NS_First", "/Game/DreamFXStateless/NS_Second"
        for folder in ("reference", "replay", "current"):
            self.make_run(folder, asset=candidate if folder == "current" else base,
                          startupErrors=0, hasGpuEmitters=False)
        manifest, cells = load_manifest()
        config = dict(sampleVersion=manifest["sampleVersion"], engine="5.8.4", build="123", distribution="source",
                      pluginCommit="123abcd", host="test", hostRevision="template1", backend="direct",
                      plugins=["DreamFX", "Niagara"], rhi="test", gpu="test", platform="Win64", exitCode=0,
                      kind="visual", sample="S08.mixed", referenceAsset=base, candidateAsset=candidate,
                      frameCount=3, evidence=".")
        descriptor = self.root / "review.json"

        def result(**edits):
            descriptor.write_text(json.dumps(dict(config, **edits)), encoding="utf-8")
            return summarize(descriptor, manifest, cells, ["S08.mixed/visual"])

        passed = result()
        self.assertTrue(passed["accepted"])
        self.assertEqual(passed["totals"]["visual"]["pass"], 1)
        self.assertEqual(passed["matrix"]["S08.mixed/runtime"]["status"], "not_run")
        for invalid in (dict(frameCount=2), dict(sample="S04.mesh"), dict(rhi="NullRHI"),
                        dict(gpu="other GPU"), dict(candidateAsset=base)):
            with self.assertRaises(ValueError):
                result(**invalid)
        # A stale summary must never override a changed capture.
        (self.root / "report.json").write_text('{"verdict":"exact"}', encoding="utf-8")
        shutil.copyfile(self.root / "replay/frame_0000.png", self.root / "replay/frame_0001.png")
        changed = result()
        self.assertFalse(changed["accepted"])
        self.assertEqual(changed["matrix"]["S08.mixed/visual"]["status"], "inconclusive")
        self.assertEqual(changed["evidence"]["visual"]["firstControlFailure"], 1)
        shutil.copyfile(self.root / "reference/frame_0001.png", self.root / "replay/frame_0001.png")
        shutil.copyfile(self.root / "current/frame_0000.png", self.root / "current/frame_0001.png")
        self.assertEqual(result()["matrix"]["S08.mixed/visual"]["status"], "fail")

    def test_exact(self):
        data = self.run_case(0, self.make_run("B"), "--baseline", self.make_run("A"))
        self.assertEqual(data["verdict"], "exact")

    def test_stationary_replay_is_inconclusive_even_when_pixels_match(self):
        data = self.run_case(3, self.make_run("B", (1, 1, 1)), "--baseline", self.make_run("A", (1, 1, 1)),
                             "--control", self.make_run("A2", (1, 1, 1)))
        self.assertEqual(data["stationary"], ["baseline", "candidate", "control"])
        self.assertEqual(data["verdict"], "inconclusive")

    def test_stationary_candidate_is_a_regression(self):
        data = self.run_case(1, self.make_run("B", (0, 0, 0)), "--baseline", self.make_run("A"),
                             "--control", self.make_run("A2"))
        self.assertEqual(data["stationary"], ["candidate"])
        self.assertEqual(data["firstFlaggedFrame"], 1)
        self.assertIn(data["maxDifferenceFrame"], (1, 2))

    def test_distinct_render_views_do_not_mix(self):
        self.run_case(2, self.make_run("editor", view="editorCapture"), "--baseline", self.make_run("A"))

    def test_tolerated(self):
        data = self.run_case(0, self.make_run("B", brightness=201), "--baseline", self.make_run("A"))
        self.assertEqual(data["verdict"], "within-tolerance")

    def test_sheet_does_not_repeat_a_boundary_burst(self):
        # A peak spans the first interval boundary. Pick the second strike too.
        rows = [{"contrastSum": v} for v in [1, 4, 9, 10, 10, 6, 8, 6, 0, 0, 0, 4]]
        self.assertEqual(visual.keyframe_indices(rows, 3), [3, 6, 11])
        self.assertEqual(visual.keyframe_indices(rows, 99), list(range(len(rows))))

    def test_small_shape_moves(self):
        data = self.run_case(1, self.make_run("B", (0, 10, 4)), "--baseline", self.make_run("A"))
        self.assertEqual(data["frames"][1]["delta"]["silhouetteIoU"], 0)
        self.assertEqual(data["frames"][1]["delta"]["changedFraction"], 1)
        self.assertEqual(data["frames"][0]["delta"]["failed"], [])
        self.assertTrue((self.root / "report/delta_0001.png").is_file())

    def test_no_control(self):
        data = self.run_case(3, self.make_run("B", (0, 10, 4)), "--baseline", self.make_run("A", deterministic=False))
        self.assertEqual(data["verdict"], "inconclusive")

    def test_failed_replay(self):
        data = self.run_case(3, self.make_run("B"), "--baseline", self.make_run("A"),
                             "--control", self.make_run("A2", (0, 10, 4)))
        self.assertTrue(data["frames"][1]["control"]["failed"])

    def test_control_allows_comparison(self):
        self.run_case(1, self.make_run("B", brightness=30), "--baseline",
                      self.make_run("A", deterministic=False), "--control", self.make_run("A2"))

    def test_invalid_or_stale_evidence(self):
        a = self.make_run("A")
        for invalid in (self.make_run("blank", (None, None)), self.make_run("other", yaw=120),
                        self.make_run("short", (0,)), self.make_run("failed", ok=False),
                        self.make_run("reordered", step=0.0002), a):
            self.run_case(2, invalid, "--baseline", a)
        self.run_case(2, self.make_run("B"), "--baseline", a, "--control", a)

    def test_missing_frame(self):
        run = self.make_run("A")
        (Path(run) / "frame_0002.png").unlink()
        self.run_case(2, run)


if __name__ == "__main__":
    unittest.main()
