"""Compares two screenshots of the same spot: the largest per-channel difference, PSNR, the share
of pixels that differ by more than a threshold, and optionally a map of the differences.

Native renderer passes are checked against GPU emulation with it (roadmap section 9.1).

usage: python perf/auto/image_diff.py a.png b.png [--threshold 8] [--map diff.png] [--min-psnr 40]
Exit code 1 when --min-psnr is given and the PSNR is below it.
"""
import argparse
import math
import sys

import numpy as np
from PIL import Image


def load(path):
    return np.asarray(Image.open(path).convert("RGB"), dtype=np.int16)


def compare(a, b, threshold=8):
    """Numbers for two RGB arrays of the same size."""
    if a.shape != b.shape:
        raise ValueError(f"sizes differ: {a.shape[1]}x{a.shape[0]} vs {b.shape[1]}x{b.shape[0]}")
    diff = np.abs(a - b)
    mse = float(np.mean(diff.astype(np.float64) ** 2))
    psnr = math.inf if mse == 0 else 10.0 * math.log10(255.0 ** 2 / mse)
    per_pixel = diff.max(axis=2)
    return {
        "max": int(diff.max()),
        "psnr": psnr,
        "over_threshold": float(np.mean(per_pixel > threshold)),
        "per_pixel": per_pixel,
    }


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--threshold", type=int, default=8, help="per-channel difference that counts")
    ap.add_argument("--map", help="write the differences (scaled x8) to this PNG")
    ap.add_argument("--min-psnr", type=float, help="fail below this PSNR")
    args = ap.parse_args(argv)
    result = compare(load(args.a), load(args.b), args.threshold)
    psnr = "identical" if math.isinf(result["psnr"]) else f"{result['psnr']:.2f} dB"
    print(f"max difference {result['max']}, PSNR {psnr}, "
          f"{100.0 * result['over_threshold']:.3f}% of pixels over {args.threshold}")
    if args.map:
        Image.fromarray(np.clip(result["per_pixel"] * 8, 0, 255).astype(np.uint8)).save(args.map)
    if args.min_psnr is not None and result["psnr"] < args.min_psnr:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
