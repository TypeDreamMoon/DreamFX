"""Audit a single UE Automation RunTests log or ReportExportPath/index.json."""
import argparse
from collections import Counter
import json
from pathlib import Path
import re


def read_json(text):
    def unique(pairs):
        obj = {}
        for key, value in pairs:
            if key in obj:
                raise ValueError(f"duplicate JSON key {key!r}")
            obj[key] = value
        return obj

    return json.loads(text, object_pairs_hook=unique)


def record(tests, path, state, reasons, faults):
    if not isinstance(path, str) or not path.strip():
        raise ValueError("missing full test path")
    if path in tests:
        faults.append(f"duplicate result for {path}")
        return
    status = {"Success": "pass", "Fail": "fail", "Skipped": "skipped",
              "NotRun": "not_run"}.get(state, "inconclusive")
    tests[path] = dict(state=state, status=status, reasons=reasons)


def parse_index(report):
    tests, faults = {}, []
    counts = Counter()
    for item in report["tests"]:
        path, state = item["fullTestPath"], item["state"]
        if state == "Success":
            counts["succeededWithWarnings" if item.get("warnings", 0) else "succeeded"] += 1
        elif state != "Skipped":  # UE 5.8 excludes skipped tests from the aggregate counters.
            counts[{"Fail": "failed", "InProcess": "inProcess", "NotRun": "notRun"}.get(state)] += 1
        reasons = []
        if item.get("errors", 0) and state == "Success":
            faults.append(f"{path} reported errors on success")
        for entry in item.get("entries", []):
            event = entry["event"]
            if event["type"] in ("Warning", "Error") or state != "Success" or SKIP.search(event["message"]):
                reasons.append(event["message"])
            if event["type"] == "Error" and state == "Success":
                faults.append(f"error event on success for {path}")
        record(tests, path, state, reasons, faults)
    for key in ("succeeded", "succeededWithWarnings", "failed", "notRun", "inProcess"):
        if report.get(key) != counts[key]:
            faults.append(f"{key} count disagrees with test records or is missing")
    return len(report["tests"]), tests, faults


CATEGORY = re.compile(r"LogAutomation(CommandLine|Controller):\s*(?:(Display|Warning|Error|Log):\s*)?(.+)$")
SKIP = re.compile(r"\b(?:skipped|skipping)\b|^\s*(?:\[skip\]|skip:)", re.I)


def parse_log(lines, observed):
    tests, faults = {}, []
    paths, starts, queues = [], Counter(), []
    found = events = None
    for line in lines:
        match = CATEGORY.search(line.rstrip())
        if not match:
            if hit := re.search(r"LogInit: Engine Version: (\d+\.\d+\.\d+)-(\d+)", line):
                observed.update(engine=hit[1], build=hit[2])
            elif hit := re.search(r"LogRHI: Using Forced RHI: (\w+)", line):
                observed["rhi"] = hit[1]
            elif re.search(r"LogInit: Command Line:.*\s-nullrhi\b", line, re.I):
                observed["rhi"] = "NullRHI"
            continue
        category, severity, message = match.groups()
        if category == "CommandLine":
            if hit := re.fullmatch(r"Found (\d+) automation tests based on .+", message, re.I):
                if found is not None:
                    faults.append("multiple discovery lists, use a single RunTests invocation")
                found = int(hit[1])
            elif hit := re.search(r"Automation Test Queue Empty (\d+) tests performed", message):
                queues.append(int(hit[1]))
                if len(tests) != found:
                    faults.append("queue drained before all completions")
            elif found is not None and len(paths) < found and not starts and not tests:
                paths.append(message.strip())
            if severity == "Error":
                faults.append(message)
            continue
        if hit := re.fullmatch(r"Test Started\. Name=\{.*\} Path=\{(.+)\}", message):
            if queues or hit[1] not in paths:
                faults.append(f"unexpected test start for {hit[1]}")
            starts[hit[1]] += 1
        elif hit := re.fullmatch(r"Test Completed\. Result=\{(\w+)\} Name=\{.*\} Path=\{(.+)\}", message):
            if queues or starts[hit[2]] != 1:
                faults.append(f"completion without one prior start for {hit[2]}")
            # UE 5.7 logs the localized display name. JSON states stay invariant.
            state = {"成功": "Success", "失败": "Fail"}.get(hit[1], hit[1])
            if state == "Success" and severity == "Error":
                faults.append(f"error on success for {hit[2]}")
            record(tests, hit[2], state, [], faults)
        elif message.startswith("BeginEvents: "):
            events = message[len("BeginEvents: "):]
        elif message.startswith("EndEvents: "):
            events = None
        elif events in tests and (severity in ("Error", "Warning") or SKIP.search(message)):
            tests[events]["reasons"].append(message)
            if severity == "Error" and tests[events]["status"] == "pass":
                faults.append(f"error event on success for {events}")
        elif severity == "Error" or SKIP.search(message):
            faults.append(message)
    if not found or found != len(paths) or len(set(paths)) != len(paths):
        faults.append("missing, incomplete or duplicate discovery list")
    if queues != [found]:
        faults.append(f"expected a single queue drain for {found} tests, got {queues}")
    for path in sorted(set(paths) - tests.keys()):
        faults.append(f"missing completion for {path}")
        record(tests, path, "InProcess" if starts[path] else "NotRun", ["missing completion"], faults)
    for path in sorted((tests.keys() | starts.keys()) - set(paths)):
        faults.append(f"undiscovered test {path}")
    for path, count in starts.items():
        if count != 1:
            faults.append(f"repeated start for {path}")
    return found, tests, faults


def audit(evidence):
    observed = {}
    with evidence.open(encoding="utf-8-sig") as stream:
        if evidence.suffix.lower() == ".json":
            found, tests, faults = parse_index(read_json(stream.read()))
        else:
            found, tests, faults = parse_log(stream, observed)
    if not tests:
        faults.append("no tests")
    for path, test in tests.items():
        if test["status"] == "pass" and any(SKIP.search(reason) for reason in test["reasons"]):
            test["status"] = "inconclusive"
        if test["status"] != "pass" and not test["reasons"]:
            test["reasons"].append(f"UE state {test['state']}")
    counts = Counter(test["status"] for test in tests.values())
    completed = sum(test["state"] in ("Success", "Fail") for test in tests.values())
    return dict(discovered=found, completed=completed, counts=dict(counts), faults=faults, tests=tests, observed=observed,
                allPassed=not faults and counts["pass"] == found)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("evidence", type=Path)
    try:
        result = audit(parser.parse_args().evidence)
    except (OSError, ValueError, KeyError, TypeError, AttributeError) as exc:
        parser.error(str(exc))
    print(json.dumps(result, indent=2))
    return 0 if result["allPassed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
