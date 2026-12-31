"""Regression tests for capture validity; no Unreal installation/import required."""
import contextlib
import importlib.util
import io
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch


class CaptureTests(unittest.TestCase):
    def setUp(self):
        self.component = Mock()
        self.capture = Mock()
        registry = SimpleNamespace(wait_for_completion=lambda: None,
                                   get_assets_by_class=lambda *a, **kw: [])
        unreal = SimpleNamespace(
            TopLevelAssetPath=lambda *a: a,
            AssetRegistryHelpers=SimpleNamespace(get_asset_registry=lambda: registry),
            load_asset=lambda path: object(), UnrealEditorSubsystem=object,
            get_editor_subsystem=lambda cls: SimpleNamespace(get_editor_world=lambda: object()),
            Vector=lambda *a: a,
            NiagaraFunctionLibrary=SimpleNamespace(spawn_system_at_location=lambda *a, **kw: self.component),
            NiagaraSimCacheCreateParameters=lambda: None,
            NiagaraSimCacheFunctionLibrary=SimpleNamespace(
                create_niagara_sim_cache=lambda world: object(),
                capture_niagara_sim_cache_immediate=self.capture),
        )
        path = Path(__file__).resolve().parents[2] / '.skill' / 'l3_equivalence.py'
        spec = importlib.util.spec_from_file_location('dreamfx_l3', path)
        self.module = importlib.util.module_from_spec(spec)
        with patch.dict(sys.modules, {'unreal': unreal}), contextlib.redirect_stdout(io.StringIO()):
            spec.loader.exec_module(self.module)
        self.module.FRAMES = 3

    @staticmethod
    def empty_frame():
        return SimpleNamespace(get_num_frames=lambda: 1, get_emitter_names=lambda: [])

    def test_failed_capture_is_not_exact(self):
        self.capture.return_value = None
        a = self.module._counts_per_frame('/Game/A')
        b = self.module._counts_per_frame('/Game/B')
        self.assertIsNone(a)
        self.assertEqual(self.module._compare(a, b), 'asset would not capture')
        self.assertEqual(self.component.destroy_component.call_count, 2)

    def test_zero_frames_and_partial_capture_fail(self):
        self.capture.return_value = SimpleNamespace(get_num_frames=lambda: 0)
        self.assertIsNone(self.module._counts_per_frame('/Game/A'))
        self.capture.side_effect = [self.empty_frame(), None]
        self.assertIsNone(self.module._counts_per_frame('/Game/A'))
        self.assertEqual(self.component.destroy_component.call_count, 2)

    def test_successful_empty_system_remains_valid(self):
        self.capture.side_effect = [self.empty_frame() for _ in range(3)]
        self.assertEqual(self.module._counts_per_frame('/Game/A'), {})
        self.assertEqual(self.capture.call_count, 3)

    def test_empty_capture_cannot_prove_equivalence(self):
        silent = {"GPU": {"n": [0, 0, 0]}}
        active = {"GPU": {"n": [0, 1, 1]}}
        for data in ({}, silent):
            self.assertTrue(self.module._compare(data, data).startswith("unobservable"))
        self.assertIn("empty", self.module._compare(silent, active))
        self.assertEqual(self.module._compare(active, active), "exact")
        self.module.L3_PAIRS = [("/Game/A", "/Game/B")]
        self.module.L3_PENDING = {0: {"a1": silent, "b": silent}}
        with patch.object(self.module, "_counts_per_frame", return_value=silent), contextlib.redirect_stdout(io.StringIO()):
            self.assertTrue(self.module.l3_side_c(0).startswith("unobservable"))

    def test_missing_or_duplicated_emitter_series_fails(self):
        frame = Mock()
        frame.get_num_frames.return_value = 1
        frame.get_emitter_names.return_value = ["Sparks"]
        for kind in ("position", "color", "vector", "vector2"):
            getattr(frame, f"read_{kind}_attribute").return_value = []
        self.capture.side_effect = [frame, self.empty_frame(), frame]
        self.assertIsNone(self.module._counts_per_frame("/Game/A"))
        frame.get_emitter_names.return_value = ["Sparks", "Sparks"]
        self.capture.side_effect = [frame]
        self.assertIsNone(self.module._counts_per_frame("/Game/A"))
        self.assertEqual(self.component.destroy_component.call_count, 2)

    def test_failed_control_is_not_nondeterminism(self):
        self.module.L3_PAIRS = [('/Game/A', '/Game/B')]
        self.module.L3_PENDING = {0: {'a1': {}, 'b': {}}}
        with patch.object(self.module, '_counts_per_frame', return_value=None), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(self.module.l3_side_c(0), 'asset would not capture')


if __name__ == '__main__':
    unittest.main()
