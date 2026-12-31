"""Build independent S01-S09 asset matrices from declared, single-run evidence."""
import argparse
from collections import Counter, defaultdict
import json
import math
from pathlib import Path
import re

from native_automation import audit, read_json
from native_s05 import audit_jobs

MANIFEST = Path(__file__).with_name("native_samples.json")
# A later successful attempt must be recorded as a separate run.
STATES = ("fail", "inconclusive", "unsupported", "skipped", "not_run", "pass")
# The engine filters NonNullRHI tests. Also check what the run descriptor claims,
# including the lightweight test whose reload assertions work on either host.
GRAPHICS_CHECKS = frozenset((
    "S02.sparks/visual", "S06.privateGraphs/runtime", "S07.multiple/runtime",
    "S07.stages/edit", "S07.stages/gpuTranslation", "S07.stages/gpuShaderMap",
    "S08.mixed/runtime", "S09.channel/runtime",
))


def load_manifest():
    manifest = read_json(MANIFEST.read_text(encoding="utf-8-sig"))
    if set(manifest["samples"]) != {f"S{i:02}" for i in range(1, 10)}:
        raise ValueError("expected S01 through S09")
    cells = {}
    for sample, group in manifest["samples"].items():
        for name, asset in group["assets"].items():
            checks = [*manifest["checks"], *asset.get("extra", [])]
            bound = {}
            for test, capabilities in asset.get("tests", {}).items():
                for capability in capabilities:
                    if capability not in checks or capability in bound:
                        raise ValueError(f"unknown or duplicate binding for {sample}.{name}/{capability}")
                    bound[capability] = test
            for check in checks:
                key = f"{sample}.{name}/{check}"
                cells[key] = (bound.get(check), asset.get("plugins", []))
    return manifest, cells


def validate(run, version):
    for key in ("engine", "build", "distribution", "pluginCommit", "host", "hostRevision",
                "backend", "rhi", "gpu", "platform", "evidence"):
        if not isinstance(run[key], str) or not run[key].strip():
            raise ValueError(f"missing {key}")
    if not re.fullmatch(r"\d+\.\d+\.\d+", run["engine"]) or not run["build"].isdigit():
        raise ValueError("expected engine major.minor.patch and numeric build")
    if run["distribution"] not in ("installed", "source"):
        raise ValueError("expected installed or source distribution")
    if type(run["sampleVersion"]) is not int or run["sampleVersion"] != version:
        raise ValueError(f"expected sampleVersion {version}")
    if type(run["exitCode"]) is not int or not re.fullmatch("[0-9a-fA-F]{7,40}", run["pluginCommit"]):
        raise ValueError("expected integer exitCode and a plugin commit hash")
    if not isinstance(run["plugins"], list) or not all(isinstance(p, str) for p in run["plugins"]):
        raise ValueError("plugins must be a list of plugin names")
    for item in run.get("measurements", []):
        if item["mode"] not in ("cold", "warm") or not item["operation"]:
            raise ValueError("expected a cold or warm measurement and operation")
        for key in ("textBytes", "ueCalls", "elapsedMs"):
            types = (int, float) if key == "elapsedMs" else (int,)
            if type(item[key]) not in types or item[key] < 0 or not math.isfinite(item[key]):
                raise ValueError(f"invalid measurement {key}")
        if not all(isinstance(item[k], list) for k in ("packages", "sourceRanges")):
            raise ValueError("expected packages and sourceRanges lists")


def gpu_evidence(lines):
    cases = ("Good", "Unchanged", "Bad1", "Bad2", "Changed", "WarmOriginal",
             "Recovered", "StrictNull", "Cpu", "Disabled", "OrdinaryNull")
    signatures, faults = {}, []
    for line in lines:
        if not re.match(r"^S03 \w+ checked\b", line):
            continue
        match = re.fullmatch(r"S03 (\w+) checked ([a-fA-F0-9]{64}/[1-9]\d*)", line)
        if not match or match[1] in signatures:
            faults.append(f"invalid or duplicate S03 package check: {line}")
            continue
        signatures[match[1]] = match[2]
    if tuple(signatures) != cases:
        faults.append("expected all eleven ordered S03 checks")
    if lines[-1:] != ["S03: OK"] or lines.count("S03: OK") != 1:
        faults.append("missing or repeated final S03 verdict")
    for anchor, protected in (("Unchanged", cases[2:6]), ("Recovered", cases[7:10])):
        for case in protected:
            if signatures.get(case) != signatures.get(anchor):
                faults.append(f"package signature changed in {case} after {anchor}")
    ok = not faults
    test = dict(status="pass" if ok else "fail", reasons=list(faults))
    return dict(allPassed=ok, tests={"Test-GpuValidation.ps1": test}, faults=faults, packages=signatures)


def evidence_for(run, path, manifest):
    kind = run.get("kind", "automation")
    if kind == "automation":
        evidence = audit(path)
        if ({"Test-GpuValidation.ps1", "native_s05.jobs"} & evidence["tests"].keys()
                or any(key.startswith("visual.") for key in evidence["tests"])):
            raise ValueError("a UE test cannot stand in for external validation")
    elif kind == "visual":
        from native_visual import audit_frames
        family, name = run["sample"].split(".")
        sample = manifest["samples"][family]["assets"][name]["visual"]
        evidence = audit_frames(run, path, sample)
    elif kind == "outline":
        pages = audit_jobs(path)
        ok = run["exitCode"] == 0 and pages["withinBudget"]
        test = dict(status="pass" if ok else "fail", reasons=[] if ok else ["S05 page budget exceeded"])
        evidence = dict(allPassed=ok, faults=[], tests={"native_s05.jobs": test}, pages=pages)
    elif kind == "gpu":
        lines = path.read_text(encoding="utf-8-sig").strip().splitlines()
        if run["rhi"].lower() != "d3d12" or run["gpu"].lower() == "none":
            raise ValueError("S03 script requires a D3D12 run")
        evidence = gpu_evidence(lines)
    else:
        raise ValueError(f"unknown evidence kind {kind!r}")
    for field, value in evidence.get("observed", {}).items():
        if run[field].lower() != value.lower():
            raise ValueError(f"log {field}={value} disagrees with declared {run[field]}")
    if run["exitCode"] != 0:
        evidence["faults"].append(f"process exit {run['exitCode']}")
        evidence["allPassed"] = False
    return evidence


def summarize(descriptor, manifest, cells, require=()):
    run = read_json(descriptor.read_text(encoding="utf-8-sig"))
    validate(run, manifest["sampleVersion"])
    evidence = evidence_for(run, descriptor.parent / run["evidence"], manifest)
    gaps = defaultdict(list)
    for gap in run.get("gaps", []):
        if gap["cell"] not in cells or gap["status"] not in STATES[:-1] or not gap["reason"].strip():
            raise ValueError("a gap needs a known cell, negative status and reason")
        gaps[gap["cell"]].append(gap)

    matrix, counts = {}, defaultdict(Counter)
    for key, (binding, plugins) in cells.items():
        check = key.split("/")[1]
        reasons = [g["reason"] for g in gaps[key]]
        states = [g["status"] for g in gaps[key]]
        missing = set(manifest["requiredPlugins"] + plugins) - set(run["plugins"])
        if missing:
            states.append("unsupported")
            reasons.append("missing plugins: " + ", ".join(sorted(missing)))
        if key in GRAPHICS_CHECKS and (run["rhi"].lower() in ("none", "nullrhi", "null", "unknown")
                                       or run["gpu"].lower() in ("none", "unknown")):
            states.append("not_run")
            reasons.append("a rendering RHI and graphics device are required for this check")
        if binding in evidence["tests"]:
            test = evidence["tests"][binding]
            states.append(test["status"])
            reasons.extend(test["reasons"])
            if evidence["faults"]:
                reasons.append("run integrity failed, see evidence.faults")
                states.append("inconclusive")
        else:
            states.append("not_run")
            reasons.append("test absent from run" if binding else "no asset assertion registered")
        status = min(states, key=STATES.index)
        counts[check][status] += 1
        matrix[key] = dict(status=status, test=binding, reasons=reasons)
    totals = {key: dict(denominator=sum(values.values()), **{s: values[s] for s in STATES})
              for key, values in counts.items()}
    required = list(require or cells)
    accepted = evidence["allPassed"] and all(matrix[key]["status"] == "pass" for key in required)
    return dict(run=run, descriptor=str(descriptor), evidence=evidence, matrix=matrix,
                totals=totals, required=required, accepted=accepted)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", nargs="+", type=Path, help="one JSON descriptor per invocation")
    parser.add_argument("--require", action="append", help="gate only this asset/check, repeatable")
    args = parser.parse_args()
    try:
        manifest, cells = load_manifest()
        if args.require and set(args.require) - cells.keys():
            raise ValueError("unknown asset/check in --require")
        runs = [summarize(path, manifest, cells, args.require) for path in args.runs]
    except (ValueError, KeyError, TypeError, AttributeError, OSError, OverflowError) as exc:
        parser.error(str(exc))
    print(json.dumps(dict(manifest=manifest, runs=runs), indent=2))
    return 0 if all(result["accepted"] for result in runs) else 1


if __name__ == "__main__":
    raise SystemExit(main())
