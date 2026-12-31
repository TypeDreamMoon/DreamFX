"""Audit the raw reference, independent replay and candidate for one native sample."""
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
from types import SimpleNamespace

# Only the visual gate needs Pillow and NumPy. Load the same scorer as visual-diff.
spec = spec_from_file_location("dfx_visual", Path(__file__).resolve().parents[2] / "Tools/Visual/dfx_visual.py")
visual = module_from_spec(spec)
spec.loader.exec_module(visual)


def audit_frames(run, directory, sample):
    base, replay, candidate = (visual.read_run(directory / k) for k in ("reference", "replay", "current"))
    identity = run["sample"]
    count = run["frameCount"]
    if type(count) is not int or count < 2 or len(candidate["frames"]) != count:
        raise ValueError("expected the declared multi-frame sequence")
    if (base["asset"] != run["referenceAsset"] or candidate["asset"] != run["candidateAsset"]
            or base["asset"].partition(".")[0].casefold() == candidate["asset"].partition(".")[0].casefold()):
        raise ValueError("expected distinct, declared baseline and candidate packages")
    if "baseline" in sample and base["asset"] != sample["baseline"]:
        raise ValueError(f"unexpected reference for {identity}")
    for capture in (base, replay, candidate):
        if (not capture["asset"].startswith(sample.get("prefix", "/"))
                or capture["hasGpuEmitters"] is not sample["gpuEmitters"]):
            raise ValueError(f"capture does not match the {identity} fixture")
        if (type(capture["seed"]) is not int or capture["seed"] < 0 or capture["startupErrors"] != 0
                or capture["gpu"].lower() == "none"):
            raise ValueError("expected a seeded capture without startup errors on a graphics device")
    # Freeze the gate independently of the review HTML and any thresholds used to generate it.
    limits = SimpleNamespace(noise=6, max_mae=2.0, max_changed=0.02, min_overlap=0.97)
    report = visual.score_captures(candidate, base, replay, limits)
    status = {"exact": "pass", "within-tolerance": "pass", "inconclusive": "inconclusive",
              "regression": "fail"}[report["verdict"]]
    test = dict(status=status, reasons=[] if status == "pass" else [report["reason"]])
    report["firstControlFailure"] = next((r["index"] for r in report["frames"] if r["control"]["failed"]), None)
    return dict(allPassed=status == "pass", tests={"visual." + identity: test}, faults=[],
                observed=dict(gpu=candidate["gpu"], rhi=candidate["rhi"]), visual=report)
