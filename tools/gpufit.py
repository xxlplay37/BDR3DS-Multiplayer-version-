"""Fit the GPU cost model to a benchmark run on the console.

    python tools/gpufit.py gpubench.csv [gpucost.txt]

gpubench.csv comes from the dev build's GPU benchmark (tools/tests/gpubench.txt, written to
sdmc:/br3ds/gpubench.csv). Each row has the measured GPU time and the frame's work counters (renderer3d.h,
GpuFeature). The fit finds non-negative ns-per-unit costs so that sum(counter * cost) matches the measured time,
prints how well each row is predicted, and writes the costs for sdmc:/br3ds/gpucost.txt (the game loads it at
start-up, and its numbers can be copied into g_gpuCost in src/gfx/renderer3d.cpp).
"""
import csv
import sys

import numpy as np

NAMES = ["frag", "frag*light", "frag tex", "frag blend", "verts", "draws", "shadow verts", "shadow pix",
         "target pix", "post pix", "frame"]


def nnls(A, b, iters=20000):
    """Non-negative least squares by projected gradient on a column-scaled problem (no scipy needed)."""
    scale = np.maximum(np.abs(A).max(axis=0), 1e-12)
    As = A / scale
    x = np.zeros(As.shape[1])
    L = np.linalg.norm(As, 2) ** 2
    for _ in range(iters):
        g = As.T @ (As @ x - b)
        x = np.maximum(0.0, x - g / L)
    return x / scale


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    rows = list(csv.DictReader(open(sys.argv[1], newline="")))
    rows = [r for r in rows if float(r["gpu_ms"]) > 0.05]
    if len(rows) < len(NAMES):
        raise SystemExit("only %d usable rows: run the whole benchmark on the console" % len(rows))
    F = np.array([[float(r["f%d" % k]) for k in range(len(NAMES))] for r in rows])
    y = np.array([float(r["gpu_ms"]) for r in rows]) * 1e6   # ns
    used = F.max(axis=0) > 0
    cost = np.zeros(len(NAMES))
    cost[used] = nnls(F[:, used], y)
    pred = F @ cost
    err = (pred - y) / y
    print("%-14s %14s" % ("feature", "ns per unit"))
    for n, c in zip(NAMES, cost):
        print("%-14s %14.4f" % (n, c))
    print("\nrow  setup                       measured  predicted")
    for r, p in zip(rows, pred):
        setup = "%s aa%s sh%s soft%s lit%s" % (r["sock"][:12], r["aa"], r["shadows"], r["soft"], r["lighting"])
        print("     %-27s %7.2f ms %7.2f ms" % (setup, float(r["gpu_ms"]), p / 1e6))
    print("\nmean abs error %.1f%%, worst %.1f%%" % (100 * np.abs(err).mean(), 100 * np.abs(err).max()))
    out = sys.argv[2] if len(sys.argv) > 2 else "gpucost.txt"
    with open(out, "w") as f:
        f.write(" ".join("%.6g" % c for c in cost) + "\n")
    print("wrote", out)


if __name__ == "__main__":
    main()
