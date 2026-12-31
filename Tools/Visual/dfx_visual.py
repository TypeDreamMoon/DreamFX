"""Inspect or compare DreamFXCapture runs. Reads rendered pixels, never loads UE assets."""
from __future__ import annotations

import argparse
import hashlib
import html
import json
import math
import os
from pathlib import Path
import subprocess
import sys
from urllib.parse import quote

try:
    import numpy as np
    from PIL import Image, ImageDraw, ImageFont
except ImportError as missing:
    raise SystemExit("DreamFX visual reports need Pillow and numpy. Use the project's Python environment.") from missing


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_run(path):
    path = Path(path).resolve(strict=True)
    manifest = path / "capture.json"
    data = json.loads(manifest.read_text(encoding="utf-8-sig"))
    require(data["version"] == 1 and data["ok"] is True, f"Capture failed or unsupported: {path}")
    for name in ("width", "height", "stride", "warmup"):
        require(type(data[name]) is int and data[name] >= (0 if name == "warmup" else 1), f"Invalid {name}")
    require(data["width"] * data["height"] <= 33_554_432, "Unsupported capture size")
    require(data["frames"] and 0 < data["step"] <= 1, "Empty sequence or invalid step")
    require(type(data["deterministic"]) is bool, "Missing determinism information")
    require(isinstance(data["asset"], str) and data["asset"], "Missing asset path")
    for key in ("distance", "yaw", "pitch", "fov"):
        require(math.isfinite(data[key]), f"Missing or invalid {key}")
    require(len(data["center"]) == 3 and all(map(math.isfinite, data["center"])), "Bad camera target")
    require(data["rhi"] and data["rhi"].lower() not in {"null", "none", "nullrhi"}, "Rendered RHI required")
    require(data["gpu"] and data["background"] and "seed" in data, "Missing capture metadata")
    for i, frame in enumerate(data["frames"]):
        t = (data["warmup"] + i * data["stride"] + 1) * data["step"]
        require(frame["index"] == i and frame["file"] == f"frame_{i:04d}.png",
                f"Missing or out-of-order frame {i} in {path}")
        require(math.isclose(frame["time"], t, rel_tol=1e-5, abs_tol=0.00001), f"Frame {i} has inconsistent timing")
    require(any(f["blank"] is False for f in data["frames"]), f"All frames were blank: {path}")
    data.setdefault("view", "offscreen")
    data["dir"] = path
    return data


def check_pair(a, b):
    for key in ("width", "height", "step", "stride", "warmup", "seed", "center", "distance", "pitch",
                "yaw", "fov", "background", "rhi", "gpu", "view"):
        require(a[key] == b[key], f"Incompatible capture settings: {key} ({a[key]} vs {b[key]})")
    require(len(a["frames"]) == len(b["frames"]), "Different frame counts")


def frame_path(run, i):
    return run["dir"] / run["frames"][i]["file"]


def pixel_data(run, i):
    file = frame_path(run, i)
    require(file.resolve(strict=True).parent == run["dir"], f"Unexpected frame path: {file}")
    with Image.open(file) as im:
        require(im.format == "PNG" and im.size == (run["width"], run["height"]), f"Bad frame: {file}")
        return np.asarray(im.convert("RGB"), dtype=np.int16)


def foreground(run, pixels, cutoff):
    bg = np.array(run["backgroundRgb"], dtype=np.int16)
    require(bg.shape == (3,) and np.all((0 <= bg) & (bg <= 255)), "Invalid background color")
    delta = np.abs(pixels - bg)
    mask = np.max(delta, axis=2) > cutoff
    return mask, int(delta.sum(where=mask[:, :, None], dtype=np.int64))


def describe(rgb, mask):
    size = int(mask.sum())
    result = {"pixels": size, "centroid": None, "bounds": None, "meanLuma": 0.0}
    if size:
        y, x = np.nonzero(mask)
        result["centroid"] = [round(float(v.mean()), 2) for v in (x, y)]
        result["bounds"] = [int(x.min()), int(y.min()), int(x.max()), int(y.max())]
        result["meanLuma"] = round(float(rgb[mask].mean(axis=0) @ [0.2126, 0.7152, 0.0722]), 3)
    return result


def compare_frame(a, b, mask_a, mask_b, args):
    """Score the union of visible pixels, so a small effect cannot hide in a large frame."""
    delta = np.abs(a - b)
    peaks = delta.max(axis=2)
    union = mask_a | mask_b
    count = int(union.sum())
    # Two dark frames still count if their colors differ above the noise floor.
    domain = union | (peaks > args.noise)
    area = int(domain.sum())
    mae = float(delta[domain].mean()) if area else 0.0
    changed = float((peaks > args.noise).sum()) / max(area, 1)
    overlap = float((mask_a & mask_b).sum()) / count if count else 1.0
    checks = {"meanError": (mae, mae <= args.max_mae),
              "changedFraction": (changed, changed <= args.max_changed),
              "silhouetteIoU": (overlap, overlap >= args.min_overlap)}
    row = {key: round(value, 7) for key, (value, _) in checks.items()}
    row.update(peakError=int(peaks.max()), failed=[key for key, (_, ok) in checks.items() if not ok])
    return row, peaks


def relative_url(path, directory):
    try:
        return quote(Path(os.path.relpath(path, directory)).as_posix())
    except ValueError:  # another Windows drive
        return path.as_uri()


def keyframe_indices(rows, tiles):
    """Favor pronounced poses and avoid adjacent picks at the same burst."""
    count = len(rows)
    tiles = min(tiles, count)
    spacing = count / tiles
    selected = []
    for i in range(tiles):
        # A sharp flash can straddle a boundary. Let adjacent intervals share
        # a small search margin while keeping at least one frame per later tile.
        pad = round(spacing * 0.1)
        start = max(i * count // tiles - pad, selected[-1] + 1 if selected else 0)
        stop = min((i + 1) * count // tiles + pad, count - tiles + i + 1)

        def score(j):
            # Visible area alone rewards a broad, almost invisible haze. Sum
            # contrast above the background instead, also for dark silhouettes.
            gap = (j - selected[-1]) / spacing if selected else 1.0
            return rows[j]["contrastSum"] * (0.25 + 0.75 * min(1.0, gap * 1.5))

        selected.append(max(range(start, stop), key=score))
    return selected


def write_sheet(run, rows, dst, tiles):
    keyframes = keyframe_indices(rows, tiles)
    tiles = len(keyframes)
    cols = min(tiles, 3)
    w, h = 432, max(140, min(432, round(432 * run["height"]/run["width"])))
    sheet = Image.new("RGB", (cols*(w+12)+12, math.ceil(tiles/cols)*(h+44)+12), "#11141c")
    draw = ImageDraw.Draw(sheet)
    try:
        font = ImageFont.load_default(size=16)
    except TypeError:  # Pillow before 10.1
        font = ImageFont.load_default()
    for k, i in enumerate(keyframes):
        x, y = 12+k%cols*(w+12), 12+k//cols*(h+44)
        with Image.open(frame_path(run, i)) as img:
            img.thumbnail((w, h), Image.Resampling.LANCZOS)
            sheet.paste(img, (x+(w-img.width)//2, y+(h-img.height)//2))
        draw.text((x+4, y+h+5), f"{i:04d}     {rows[i]['time']:.3f} s", font=font, fill="#80e7cd")
        rows[i]["keyframe"] = True
    sheet.save(dst / "keyframes.jpg", quality=92)
    return keyframes


def write_video(run, out):
    """Encode the reviewed frames in simulation time. Keep metrics on the source PNGs."""
    # Run in the capture directory so '%' characters elsewhere in the path are
    # never interpreted as part of FFmpeg's frame-number pattern.
    fps = 1.0 / (run["step"] * run["stride"])
    name = "preview.mp4"
    cmd = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-nostdin", "-n",
           "-framerate", f"{fps:.10g}", "-start_number", "0", "-i", "frame_%04d.png",
           "-frames:v", str(len(run["frames"])), "-an", "-c:v", "libx264",
           "-threads", "4", "-vf", "pad=ceil(iw/2)*2:ceil(ih/2)*2,format=yuv420p",
           "-crf", "15", "-movflags", "+faststart", str(out / name)]
    result = subprocess.run(cmd, cwd=run["dir"], check=False)
    require(result.returncode == 0 and (out / name).stat().st_size > 0, "Could not encode the preview")
    return name


def score_captures(candidate, base, control, args, out=None):
    """Score loaded manifests from their PNGs. Omitting out performs a read-only audit."""
    if control:
        require(base and base["asset"] == control["asset"], "Control must be a second capture of the baseline asset")
        require(control["dir"] not in (base["dir"], candidate["dir"]), "Use an independent control capture")
        check_pair(base, control)
    if base:
        check_pair(base, candidate)
        require(base["dir"] != candidate["dir"], "Expected two independent captures")
    if out is not None:
        out.mkdir(parents=True, exist_ok=False)
    rows = []
    first_pixels, changing = {}, set()

    def check_motion(role, pixels):
        # Retain only a fingerprint for each first full-sized frame. Stop hashing on the
        # first difference, even when the foreground silhouette itself hasn't changed.
        if role not in changing:
            signature = hashlib.sha256(pixels).digest()
            if first_pixels.setdefault(role, signature) != signature:
                changing.add(role)

    for i, record in enumerate(candidate["frames"]):
        rgb = pixel_data(candidate, i)
        check_motion("candidate", rgb)
        mask, signal = foreground(candidate, rgb, args.noise)
        row = dict(index=i, time=record["time"], contrastSum=signal, **describe(rgb, mask))
        if out is not None:
            row["image"] = relative_url(frame_path(candidate, i), out)
        if base:
            ref = pixel_data(base, i)
            check_motion("baseline", ref)
            ref_mask, _ = foreground(base, ref, args.noise)
            row["reference"] = describe(ref, ref_mask)
            row["delta"], peaks = compare_frame(ref, rgb, ref_mask, mask, args)
            if out is not None:
                row["baseline"] = relative_url(frame_path(base, i), out)
                row["heatmap"] = f"delta_{i:04d}.png"
                intensity = np.clip(peaks * 5, 0, 255)
                heat = np.stack((intensity, intensity * 3 // 5, intensity // 5), axis=-1)
                Image.fromarray(heat.astype(np.uint8)).save(out / row["heatmap"])
            if control:
                check = pixel_data(control, i)
                check_motion("control", check)
                replay_mask, _ = foreground(control, check, args.noise)
                row["control"], _ = compare_frame(ref, check, ref_mask, replay_mask, args)
        rows.append(row)
    require(any(r["pixels"] for r in rows), "No visible candidate pixels above the selected noise floor")
    frozen = sorted(set(first_pixels) - changing) if len(rows) > 1 else []
    verdict, reason = "preview", "Captured sequence"
    if base:
        require(any(r["reference"]["pixels"] for r in rows), "No visible reference pixels")
        if "baseline" in frozen or "control" in frozen:
            verdict, reason = "inconclusive", "All pixels were stationary in the baseline or replay. Check timing and simulation"
        elif control and any(r["control"]["failed"] for r in rows):
            verdict, reason = "inconclusive", "The baseline differs from its own replay"
        elif "candidate" in frozen:
            verdict, reason = "regression", "The candidate is frozen across the sampled sequence"
        elif not any(r["delta"]["peakError"] for r in rows):
            verdict, reason = "exact", "Every RGB sample matches"
        elif not control and not (base["deterministic"] and candidate["deterministic"]):
            verdict, reason = "inconclusive", "Variable simulation. Capture the baseline again and supply --control"
        elif any(r["delta"]["failed"] for r in rows):
            verdict, reason = "regression", "One or more frames exceed the selected thresholds"
        else:
            verdict, reason = "within-tolerance", "All frames are inside the selected thresholds"

    def visible_span(field):
        active = [r["time"] for r in rows if (r[field] if field else r)["pixels"]]
        return [active[0], active[-1]]

    return {"version": 1, "verdict": verdict, "reason": reason, "asset": candidate["asset"],
              "visibleSpan": visible_span(None), "baselineSpan": visible_span("reference") if base else None,
              "baseline": base["asset"] if base else None, "control": bool(control),
              "settings": {k: v for k, v in candidate.items() if k not in {"dir", "frames", "error"}},
              "thresholds": {"noise": args.noise, "maxMAE": args.max_mae, "maxChanged": args.max_changed,
                             "minOverlap": args.min_overlap},
              "stationary": frozen,
              "firstFlaggedFrame": next((r["index"] for r in rows if r.get("delta", {}).get("failed")), None),
              "maxDifferenceFrame": max(range(len(rows)), key=lambda i: rows[i]["delta"]["peakError"])
                                    if base and any(r["delta"]["peakError"] for r in rows) else None,
              "frames": rows}


def render_report(args):
    candidate = read_run(args.capture)
    base = read_run(args.baseline) if args.baseline else None
    control = read_run(args.control) if args.control else None
    out = Path(args.out).resolve()
    report = score_captures(candidate, base, control, args, out)
    verdict, reason, rows = report["verdict"], report["reason"], report["frames"]
    report["keyframes"] = write_sheet(candidate, rows, out, args.tiles)
    if args.video:
        report["video"] = write_video(candidate, out)
    encoded = json.dumps(report, ensure_ascii=False, allow_nan=False)
    (out / "report.json").write_text(encoded + "\n", encoding="utf-8")
    template = Path(__file__).with_name("viewer.html").read_text(encoding="utf-8")
    rendered = template.replace("{{title}}", html.escape(candidate["asset"].split("/")[-1]))
    rendered = rendered.replace("{{data}}", encoded.replace("<", r"\u003c"))
    (out / "index.html").write_text(rendered, encoding="utf-8")
    print(f"{verdict} | {reason} | {len(rows)} frames | {out / 'index.html'}")
    return {"regression": 1, "inconclusive": 3}.get(verdict, 0)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", help="Directory containing capture.json")
    parser.add_argument("--out", required=True, help="New directory for the review")
    parser.add_argument("--video", action="store_true", help="Also encode the candidate to MP4 with FFmpeg")
    parser.add_argument("--baseline")
    parser.add_argument("--control")
    parser.add_argument("--tiles", type=int, default=6)
    parser.add_argument("--noise", type=int, default=6, help="Ignore RGB deltas of this many levels or fewer")
    parser.add_argument("--max-mae", type=float, default=2.0)
    parser.add_argument("--max-changed", type=float, default=0.02)
    parser.add_argument("--min-overlap", type=float, default=0.97)
    args = parser.parse_args(argv)
    try:
        require(0 <= args.noise < 255 and 0 <= args.max_mae <= 255 and 1 <= args.tiles <= 48 and
                0 <= args.max_changed <= 1 and 0 <= args.min_overlap <= 1, "Invalid threshold or sheet size")
        return render_report(args)
    except (ValueError, KeyError, TypeError, AttributeError, OSError, OverflowError) as exc:
        print(f"DreamFX: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
