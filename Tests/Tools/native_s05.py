"""Generate the S05 source family and measure saved same-session responses offline."""
import argparse
import json
from pathlib import Path

CHEAT_SHEET = Path(__file__).resolve().parents[2] / "DreamSource/FX/CheatSheet/NS_CheatSheetSparks.dfs"
BUDGET = 16 * 1024


def expression():
    # Keep the compiler's expression tree shallow. All terms affect the alpha ramp.
    terms = [f"saturate(1.0 - Particles.NormalizedAge * {1 + i / 512:.9f})" for i in range(512)]
    while len(terms) > 1:
        terms = [f"({a} +\n                {b})" for a, b in zip(terms[::2], terms[1::2])]
    return f"float4(User.Tint.rgb, {terms[0]} / 512.0)"


def generate(directory):
    # Reuse the module calls and input choices exercised by the checked-in source.
    source = CHEAT_SHEET.read_text(encoding="utf-8-sig")
    header = 'System(Name="CheatSheet/NS_CheatSheetSparks", Root="Plugin.DreamFX")'
    emitter = "    Emitter Sparks\n"
    alpha = "float4(User.Tint.rgb, saturate(1.0 - Particles.NormalizedAge))"
    if any(source.count(key) != 1 for key in (header, emitter, alpha)):
        raise ValueError("cheat sheet layout changed, review the S05 fixture before regenerating")
    settings, body = source.split(header)[1].rstrip().removesuffix("}").split(emitter)
    hlsl = expression()
    files = {
        "E_S05Shared.dfe": 'Emitter(Name="NativeS05/E_S05Shared", Root="Game")\n' + body,
        "NS_S05Parent.dfs": 'System(Name="NativeS05/NS_S05Parent", Root="Game")' + settings
                            + '    Emitter Inherited from "E_S05Shared" {}\n}\n',
        "NS_S05Child.dfs": 'System(Name="NativeS05/NS_S05Child", Root="Game", Parent="NS_S05Parent.dfs")\n'
                           '{\n    Properties = { float SparkSpeed = 360.0; }\n'
                           '    Emitter Shared from "E_S05Shared" {}\n'
                           + emitter + body.replace(alpha, hlsl) + "}\n",
    }
    directory.mkdir(parents=True, exist_ok=False)
    sizes = {}
    for name, text in files.items():
        with (directory / name).open("xb") as output:
            sizes[name] = output.write(text.encode("utf-8"))
    return {"sourceBytes": sizes, "hlslBytes": len(hlsl.encode("utf-8")), "defaultBudget": BUDGET}


def payload(response):
    if response.get("ok", True) is not True:
        raise ValueError("failed response")
    if "revision" in response:
        return response
    children = [value for value in response.values() if isinstance(value, dict) and "revision" in value]
    if len(children) != 1:
        raise ValueError("expected one scope payload per response")
    return children[0]


def measure(request, outline, scope, budget=BUDGET):
    if budget <= 0:
        raise ValueError("expected a positive byte budget")
    raw = [path.read_bytes() for path in (request, outline, scope)]
    query, page, full = [json.loads(data.decode("utf-8-sig")) for data in raw]
    if not all(isinstance(item, dict) and item for item in (query, page, full)):
        raise ValueError("expected JSON objects for request, outline and readScope")
    if "requestId" in query and page.get("requestId") != query["requestId"]:
        raise ValueError("outline requestId mismatch")
    page, full = payload(page), payload(full)
    if page.get("scope") != "/" or full.get("scope") != "/" or not isinstance(page.get("scopes"), list) or not page["scopes"]:
        raise ValueError("expected an outline and a complete readScope of the root scope")
    revision = page.get("revision")
    text = full.get("text")
    if not isinstance(revision, str) or not revision.strip() or full.get("revision") != revision:
        raise ValueError("absent or mismatched revisions, repeat both reads in the same session")
    if not isinstance(text, str) or expression() not in text.replace("\r\n", "\n"):
        raise ValueError("expected the complete S05 HLSL expression in readScope.text")
    return {"requestBytes": len(raw[0]), "outlineBytes": len(raw[1]), "readScopeBytes": len(raw[2]),
            "textBytes": len(text.encode("utf-8")), "budget": budget, "withinBudget": len(raw[1]) <= budget,
            "revision": revision, "nextOffset": page.get("nextOffset")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("generate").add_argument("directory", type=Path)
    check = commands.add_parser("measure")
    for name in ("request", "outline", "scope"):
        check.add_argument(name, type=Path)
    check.add_argument("--budget", type=int, default=BUDGET)
    args = parser.parse_args()
    try:
        if args.command == "generate":
            result = generate(args.directory)
        else:
            result = measure(args.request, args.outline, args.scope, args.budget)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    print(json.dumps(result, indent=2))
    return 1 if result.get("withinBudget") is False else 0


if __name__ == "__main__":
    raise SystemExit(main())
