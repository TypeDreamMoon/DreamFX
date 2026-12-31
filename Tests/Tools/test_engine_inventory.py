"""Exercise engine layout reporting without launching tools or writing in a real installation."""
import contextlib
import importlib.util
import io
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch


repo = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("inventory", repo / "Tools/Inspect-DreamFXEngines.py")
inventory = importlib.util.module_from_spec(spec)
spec.loader.exec_module(inventory)


class EngineInventoryTests(unittest.TestCase):
    def setUp(self):
        (repo / ".tmp").mkdir(exist_ok=True)
        scratch = tempfile.TemporaryDirectory(dir=repo / ".tmp")
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name) / "UE_5.8"
        self.engine = self.root / "Engine"

    def put(self, rel, text="fixture"):
        path = self.engine / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    def manifest(self, folder, names, build="same"):
        modules = {name: f"UnrealEditor-{name}.dll" for name in names}
        for file in modules.values():
            self.put(folder / file)
        self.put(folder / "UnrealEditor.modules", json.dumps(dict(BuildId=build, Modules=modules)))

    def layout(self, minor=8):
        for item in inventory.REQUIRED:
            self.put(item)
        self.put("Build/Build.version", json.dumps(dict(MajorVersion=5, MinorVersion=minor, PatchVersion=4, Changelist=0)))
        self.put(inventory.BIN / "UnrealEditor-Cmd.exe")
        self.manifest(inventory.BIN, ["DataHierarchyEditor"])
        self.manifest(inventory.NIAGARA / inventory.BIN, inventory.MODULES)
        if minor >= 8:
            self.put(inventory.EXTERNAL, "\n".join(f"static void {name}();" for name in inventory.EXTERNAL_CALLS))

    def read(self):
        return inventory.inspect_engine(self.root, None)

    def test_missing_and_corrupt_version_never_inferred_from_directory(self):
        self.assertIsNone(self.read()["version"])
        self.assertEqual("unavailable", self.read()["source"]["editHeader"])
        self.put("Build/Build.version", "{")
        self.assertEqual("incomplete", self.read()["layout"])
        self.layout()
        self.assertEqual("5.8.4", self.read()["version"])
        self.assertEqual("present", self.read()["layout"])
        self.assertEqual("notRun", self.read()["validation"])

    def test_older_layout_and_channel_header(self):
        self.layout(6)
        self.put(inventory.SOURCE / "Niagara/Public/NiagaraDataChannelPublic.h",
                 "class UNiagaraDataChannelAsset : public UObject {};")
        row = inventory.inspect_engine(self.engine, None)
        self.assertEqual("5.6.4", row["version"])
        self.assertEqual("compat", row["source"]["editHeader"])
        self.assertEqual(["NiagaraDataChannelPublic.h"], row["source"]["dataChannelAssetHeaders"])
        self.assertEqual("notRun", row["editorExports"]["status"])
        self.assertEqual([], row["issues"])

    def test_mismatched_modules_then_repaired(self):
        self.layout()
        self.manifest(inventory.BIN, ["DataHierarchyEditor"], "stale")
        self.assertIn("Engine and Niagara module BuildIds differ", self.read()["issues"])
        self.manifest(inventory.BIN, [])
        self.assertTrue(any("DataHierarchyEditor" in issue for issue in self.read()["issues"]))
        self.manifest(inventory.BIN, ["DataHierarchyEditor"])
        self.assertEqual([], self.read()["issues"])

    def test_partial_editor_header_and_comments(self):
        self.layout(7)
        self.put(inventory.EXTERNAL, "static void AddModule(); // static void AddEmitter();\n"
                                     "/* static void GetModuleTopology(); */")
        row = self.read()
        self.assertEqual("incomplete", row["layout"])
        self.assertTrue(row["source"]["editDeclarations"]["AddModule"])
        self.assertFalse(row["source"]["editDeclarations"]["AddEmitter"])
        self.layout()
        self.assertEqual([], self.read()["issues"])

    def test_dumpbin_failure_missing_symbol_and_recovery(self):
        self.layout()
        with patch.object(subprocess, "run") as command:
            command.side_effect = subprocess.CalledProcessError(1, "dumpbin")
            row = inventory.inspect_engine(self.root, "dumpbin")
            self.assertEqual("unavailable", row["editorExports"]["status"])
            self.assertEqual("incomplete", row["layout"])
            command.side_effect = None
            command.return_value.stdout = b"  1 A 0000ABCD ?AddModule@UNiagaraExternalEditUtilities@@stub\n"
            self.assertIn("Missing required external editor DLL exports",
                          inventory.inspect_engine(self.root, "dumpbin")["issues"])
            command.return_value.stdout += b"  2 B 0000ABCD ?AddEmitter@UNiagaraExternalEditUtilities@@stub\n"
            command.return_value.stdout += b"  3 C 0000ABCD ?GetModuleTopology@UNiagaraExternalEditUtilities@@stub\n"
            recovered = inventory.inspect_engine(self.root, "dumpbin")
            self.assertEqual([], recovered["issues"])
            self.assertEqual("inspected", recovered["editorExports"]["status"])
            self.assertEqual("notRun", recovered["validation"])

    def test_direct_path_needs_both_map_nodes(self):
        self.layout()
        self.put(inventory.PUBLIC / "NiagaraNodeCustomHlsl.h",
                 "NIAGARAEDITOR_API void SetCustomHlsl(); NIAGARAEDITOR_API void InitAsCustomHlslDynamicInput();")
        self.put(inventory.PUBLIC / "NiagaraNodeWithDynamicPins.h",
                 "NIAGARAEDITOR_API UEdGraphPin* RequestNewTypedPin(FName Name);")
        self.put(inventory.PUBLIC / "NiagaraGraph.h",
                 "NIAGARAEDITOR_API UNiagaraScriptVariable* AddParameter(FNiagaraVariableMetaData Data);")
        self.put(inventory.EDITOR / "Private/NiagaraNodeParameterMapGet.h",
                 "UCLASS(MinimalAPI) class UNiagaraNodeParameterMapGet {};")
        self.assertIn("Direct graph path lacks the private MapSet declaration", self.read()["issues"])
        self.put(inventory.EDITOR / "Private/NiagaraNodeParameterMapSet.h",
                 "UCLASS(MinimalAPI) class UNiagaraNodeParameterMapSet {};")
        self.assertIn("Direct graph path requires GraphEditor", self.read()["issues"])
        self.put("Source/Editor/GraphEditor/GraphEditor.Build.cs")
        self.assertEqual([], self.read()["issues"])
        self.assertTrue(all(self.read()["source"]["directGraphDeclarations"].values()))

    def test_cli_keeps_every_row_and_never_writes(self):
        self.layout()
        def snapshot():
            return {p: (p.read_bytes(), p.stat().st_mtime_ns) for p in self.engine.rglob("*") if p.is_file()}
        before = snapshot()
        stream = io.StringIO()
        with contextlib.redirect_stdout(stream):
            self.assertEqual(1, inventory.main([str(self.root / "missing"), str(self.root)]))
        report = json.loads(stream.getvalue())
        self.assertEqual(["incomplete", "present"], [row["layout"] for row in report["engines"]])
        self.assertNotIn(self.root.parent.name, stream.getvalue())
        self.assertEqual(before, snapshot())


if __name__ == "__main__":
    unittest.main()
