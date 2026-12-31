"""Read local UE 5.3-5.9 source layouts and optional Win64 export evidence. Never starts UE."""
import argparse
import json
from pathlib import Path
import re
import subprocess
import sys


REPO = Path(__file__).resolve().parents[1]
NIAGARA = Path("Plugins/FX/Niagara")
SOURCE = NIAGARA / "Source"
EDITOR = SOURCE / "NiagaraEditor"
PUBLIC = EDITOR / "Public"
EXTERNAL = PUBLIC / "NiagaraExternalSystemEditorUtilities.h"
BIN = Path("Binaries/Win64")
MODULES = ("Niagara", "NiagaraCore", "NiagaraEditor", "NiagaraShader")
REQUIRED = (
    "Source/Editor/DataHierarchyEditor/DataHierarchyEditor.Build.cs",
    "Source/Editor/DataHierarchyEditor/Public/DataHierarchyViewModelBase.h",
    "Source/Runtime/Core/Public/Misc/EngineVersionComparison.h",
    "Plugins/Runtime/Database/SQLiteCore/Source/SQLiteCore/SQLiteCore.Build.cs",
    NIAGARA / "Niagara.uplugin",
    *(SOURCE / name / (name + ".Build.cs") for name in MODULES),
    SOURCE / "Niagara/Classes/NiagaraSystem.h",
    SOURCE / "Niagara/Classes/NiagaraEmitter.h",
    SOURCE / "NiagaraShader/Public/NiagaraShader.h",
    PUBLIC / "ViewModels/HierarchyEditor/NiagaraUserParametersHierarchyViewModel.h",
    PUBLIC / "ViewModels/NiagaraSystemViewModel.h",
    PUBLIC / "ViewModels/Stack/NiagaraStackFunctionInput.h",
    PUBLIC / "ViewModels/Stack/NiagaraStackModuleItem.h",
    PUBLIC / "ViewModels/Stack/NiagaraStackGraphUtilities.h",
    PUBLIC / "NiagaraGraph.h",
    PUBLIC / "NiagaraNodeCustomHlsl.h",
    PUBLIC / "NiagaraNodeWithDynamicPins.h",
)
EXTERNAL_CALLS = ("AddEmitter", "AddModule", "GetModuleTopology")
BATCH_CALLS = ("ClearScriptStack", "RefreshScriptStack", "GetEmitterParameterDefaults",
               "SetEmitterParameterDefault", "CleanUpStaleEmitterParameters")
GRAPH_CALLS = {
    "SetCustomHlsl": ("UNiagaraNodeCustomHlsl", ""),
    "InitAsCustomHlslDynamicInput": ("UNiagaraNodeCustomHlsl", ""),
    "RequestNewTypedPin": ("UNiagaraNodeWithDynamicPins", "FName"),
    "AddParameter": ("UNiagaraGraph", "FNiagaraVariableMetaData"),
}


def read_json(path, issues):
    try:
        data = json.loads(path.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError) as exc:
        issues.append(f"{path.parent.name}/{path.name}: {type(exc).__name__}")
        return {}
    if not isinstance(data, dict):
        issues.append(f"{path.name}: object required")
        return {}
    return data


def source_shapes(engine, issues):
    def header(rel):
        if not (engine / rel).is_file():
            return ""
        try:
            source = (engine / rel).read_text(encoding="utf-8-sig")
        except (OSError, UnicodeError) as exc:
            issues.append(f"{rel}: {type(exc).__name__}")
            return ""
        return re.sub(r"//[^\n]*|/\*.*?\*/", " ", source, flags=re.S)

    external = header(EXTERNAL)
    calls = {name: bool(re.search(r"\bstatic\s+void\s+" + name + r"\s*\(", external))
             for name in EXTERNAL_CALLS + BATCH_CALLS}
    calls["deferRefresh"] = bool(re.search(r"\bAddModule\s*\([^)]*\bbDeferStackRefresh\b", external))
    system = header(SOURCE / "Niagara/Classes/NiagaraSystem.h")
    calls["suppressCompile"] = bool(re.search(r"\bvoid\s+SetSuppressCompileRequests\s*\(", system))
    direct = {}
    for name, (owner, token) in GRAPH_CALLS.items():
        text = header(PUBLIC / (owner[1:] + ".h"))
        pattern = r"\bNIAGARAEDITOR_API\s+[^;{}()]*\b" + name + r"\s*\([^)]*" + token
        direct[name] = bool(re.search(pattern, text))
    for suffix in ("Get", "Set"):
        node = "NiagaraNodeParameterMap" + suffix
        text = header(EDITOR / "Private" / (node + ".h"))
        direct[node] = bool(re.search(r"UCLASS\(\s*MinimalAPI\s*\)\s*class\s+U" + node + r"\b", text))

    data_channel = [name for name in ("NiagaraDataChannelAsset.h", "NiagaraDataChannelPublic.h")
                    if re.search(r"\bclass\s+(?:NIAGARA_API\s+)?UNiagaraDataChannelAsset\s*:",
                                 header(SOURCE / "Niagara/Public" / name))]
    external_present = (engine / EXTERNAL).is_file()
    if external_present and not all(calls[name] for name in EXTERNAL_CALLS):
        issues.append("External edit header is present but required declarations are missing")
    if all(value for key, value in direct.items() if key != "NiagaraNodeParameterMapSet") and not all(direct.values()):
        issues.append("Direct graph path lacks the private MapSet declaration")
    if all(direct.values()) and not (engine / "Source/Editor/GraphEditor/GraphEditor.Build.cs").is_file():
        issues.append("Direct graph path requires GraphEditor")
    edit_path = "external" if external_present else "compat" if (engine / PUBLIC).is_dir() else "unavailable"
    return dict(editHeader=edit_path, editDeclarations=calls,
                directGraphDeclarations=direct, dataChannelAssetHeaders=data_channel,
                statelessInternalHeader=(engine / SOURCE / "Niagara/Internal/Stateless/NiagaraStatelessEmitter.h").is_file())


def win64_layout(engine, issues):
    ids = {}
    if not (engine / BIN / "UnrealEditor-Cmd.exe").is_file():
        issues.append("Win64 commandlet executable missing")
    for label, folder, names in (("engine", engine / BIN, ("DataHierarchyEditor",)),
                                  ("niagara", engine / NIAGARA / BIN, MODULES)):
        manifest = read_json(folder / "UnrealEditor.modules", issues)
        build_id = manifest.get("BuildId")
        ids[label] = build_id if isinstance(build_id, str) and build_id.strip() else None
        modules = manifest.get("Modules")
        if not ids[label] or not isinstance(modules, dict):
            issues.append(f"{label}: missing BuildId or Modules")
            continue
        for name in names:
            dll = f"UnrealEditor-{name}.dll"
            if modules.get(name) != dll or not (folder / dll).is_file():
                issues.append(f"{name}: missing Win64 module entry or DLL")
    if all(ids.values()) and ids["engine"] != ids["niagara"]:
        issues.append("Engine and Niagara module BuildIds differ")
    return ids


def exports(path, dumpbin, issues):
    if not path.is_file():
        return None
    try:
        proc = subprocess.run([str(dumpbin), "/nologo", "/exports", str(path)], capture_output=True,
                              timeout=30, check=True)
    except (OSError, subprocess.SubprocessError) as exc:
        issues.append(f"{path.name}: dumpbin {type(exc).__name__}")
        return None
    names = re.findall(r"^\s*\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+(\?\S+)", proc.stdout.decode("ascii", "ignore"), re.M)
    if not names:
        issues.append(f"{path.name}: no decorated exports recognized")
        return None
    return names


def inspect_engine(root, dumpbin):
    root = Path(root)
    engine = root if root.name.lower() == "engine" else root / "Engine"
    issues = []
    version = read_json(engine / "Build/Build.version", issues)
    numbers = [version.get(key) for key in ("MajorVersion", "MinorVersion", "PatchVersion", "Changelist")]
    valid = all(type(n) is int and n >= 0 for n in numbers)
    if not valid:
        issues.append("Incomplete engine version")
    elif numbers[0] != 5 or not 3 <= numbers[1] <= 9:
        issues.append("Version outside the 5.3-5.9 inventory")
    missing = [Path(item).as_posix() for item in REQUIRED if not (engine / item).is_file()]
    if missing:
        issues.append("Missing required source files")
    shapes = source_shapes(engine, issues)
    if valid and numbers[1] >= 8 and shapes["editHeader"] != "external":
        issues.append("Missing expected external edit header on UE 5.8+")
    ids = win64_layout(engine, issues)
    symbols = {"status": "notRun"}
    if dumpbin:
        names = exports(engine / NIAGARA / BIN / "UnrealEditor-NiagaraEditor.dll", dumpbin, issues)
        if names is None:
            symbols["status"] = "unavailable"
        else:
            def has(name, owner, token=""):
                return any(s.startswith(f"?{name}@{owner}@@") and token in s for s in names)

            edit = {name: has(name, "UNiagaraExternalEditUtilities") for name in EXTERNAL_CALLS + BATCH_CALLS}
            graph = {name: has(name, *args) for name, args in GRAPH_CALLS.items()}
            symbols = dict(status="inspected", edit=edit, graph=graph)
            if shapes["editHeader"] == "external" and not all(edit[key] for key in EXTERNAL_CALLS):
                issues.append("Missing required external editor DLL exports")
            if all(shapes["editDeclarations"].values()) and not all(edit.values()):
                issues.append("Batch declarations lack corresponding DLL exports")
            if all(shapes["directGraphDeclarations"].values()) and not all(graph.values()):
                issues.append("Direct graph declarations lack corresponding DLL exports")
    return dict(rootLabel=engine.parent.name, version=".".join(map(str, numbers[:3])) if valid else None,
                changelist=numbers[3] if valid else None,
                installedMarker=(engine / "Build/InstalledBuild.txt").is_file(), missingSource=missing,
                source=shapes, win64BuildIds=ids, editorExports=symbols, issues=issues,
                layout="incomplete" if issues else "present", validation="notRun")


def revision():
    if not (REPO / ".git").exists():
        return None
    try:
        return subprocess.run(["git", "--no-optional-locks", "-C", str(REPO), "rev-parse", "--verify", "HEAD"],
                              capture_output=True, check=True, timeout=10, text=True).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return None


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("roots", nargs="+", type=Path, help="UE installation or Engine directory")
    parser.add_argument("--dumpbin", type=Path, help="absolute path to a trusted MSVC dumpbin executable")
    args = parser.parse_args(argv)
    if args.dumpbin and (not args.dumpbin.is_absolute() or not args.dumpbin.is_file()):
        parser.error("--dumpbin must name an existing executable by absolute path")
    rows = [inspect_engine(root, args.dumpbin) for root in args.roots]
    print(json.dumps(dict(version=1, pluginCheckout=revision(), engines=rows), indent=2))
    return int(any(row["issues"] for row in rows))


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
