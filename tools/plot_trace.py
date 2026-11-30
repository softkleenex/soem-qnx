#!/usr/bin/env python3
"""Plot an ecat_rt_demo trace (-o trace.csv) as a self-contained SVG.

    python3 tools/plot_trace.py trace.csv [-o trace.svg] [--title TEXT]

Panels: the X/Y path of the two axes (should be a circle), cycle jitter (or wake-up
latency for old traces) over time, and its histogram. Standard library only.
"""

import argparse
import csv
import html
import math
import sys


def load(path):
    rows = []
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            rows.append(r)
    if not rows:
        sys.exit("empty trace")
    return rows


def polyline(points, color, width=1.2):
    pts = " ".join(f"{x:.1f},{y:.1f}" for x, y in points)
    return f'<polyline fill="none" stroke="{color}" stroke-width="{width}" points="{pts}"/>'


def text(x, y, s, size=12, anchor="start", color="#222", weight="normal"):
    return (f'<text x="{x:.1f}" y="{y:.1f}" font-size="{size}" text-anchor="{anchor}" '
            f'fill="{color}" font-weight="{weight}" font-family="Helvetica,Arial,sans-serif">'
            f"{html.escape(s)}</text>")


def frame(x, y, w, h, title):
    return [f'<rect x="{x}" y="{y}" width="{w}" height="{h}" fill="#fff" stroke="#ccc"/>',
            text(x + 8, y + 18, title, 13, weight="bold")]


def percentile(sorted_vals, p):
    if not sorted_vals:
        return 0
    k = min(len(sorted_vals) - 1, max(0, int(math.ceil(p * len(sorted_vals))) - 1))
    return sorted_vals[k]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("trace")
    ap.add_argument("-o", "--out")
    ap.add_argument("--title", default="ecat_rt_demo")
    a = ap.parse_args()
    rows = load(a.trace)
    out = a.out or a.trace.rsplit(".", 1)[0] + ".svg"

    t = [float(r["t"]) for r in rows]
    # cycle jitter |period - cycle| when the trace has it (newer ecat_rt_demo), else wake-up latency
    key, what = ("jitter_ns", "Cycle jitter") if "jitter_ns" in rows[0] else ("latency_ns", "Wake-up latency")
    lat = [int(r[key]) / 1000.0 for r in rows]
    rtt = [int(r["rtt_ns"]) / 1000.0 for r in rows]
    has_xy = "x" in rows[0] and "y" in rows[0]

    W, H = 1200, 460
    svg = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}">',
           f'<rect width="{W}" height="{H}" fill="#f6f7f9"/>',
           text(20, 30, a.title, 18, weight="bold")]

    # Panel 1: XY path
    px, py, pw, ph = 20, 50, 380, 390
    svg += frame(px, py, pw, ph, "Axis X/Y path (counts)")
    if has_xy:
        xs = [int(r["x"]) for r in rows]
        ys = [int(r["y"]) for r in rows]
        m = max(1, max(max(map(abs, xs)), max(map(abs, ys))))
        cx, cy, s = px + pw / 2, py + 30 + (ph - 40) / 2, (min(pw, ph - 40) / 2 - 20) / m
        step = max(1, len(xs) // 4000)
        svg.append(f'<line x1="{px+10}" y1="{cy}" x2="{px+pw-10}" y2="{cy}" stroke="#eee"/>')
        svg.append(f'<line x1="{cx}" y1="{py+30}" x2="{cx}" y2="{py+ph-10}" stroke="#eee"/>')
        svg.append(polyline([(cx + xs[i] * s, cy - ys[i] * s) for i in range(0, len(xs), step)], "#2563eb"))
        svg.append(text(px + 8, py + ph - 10, f"±{m} counts", 11, color="#666"))
    else:
        svg.append(text(px + 20, py + 60, "no axis data in trace", 12, color="#666"))

    # Panel 2: latency over time
    qx, qy, qw, qh = 420, 50, 440, 390
    svg += frame(qx, qy, qw, qh, f"{what} per cycle (µs)")
    lmax = max(lat) if lat else 1
    ymax = max(10.0, lmax * 1.1)
    tmax = max(t[-1], 1e-6)
    step = max(1, len(t) // 2000)
    gx0, gy0, gw, gh = qx + 50, qy + 40, qw - 70, qh - 80
    for frac in (0, 0.25, 0.5, 0.75, 1.0):
        yy = gy0 + gh - frac * gh
        svg.append(f'<line x1="{gx0}" y1="{yy:.1f}" x2="{gx0+gw}" y2="{yy:.1f}" stroke="#eee"/>')
        svg.append(text(gx0 - 6, yy + 4, f"{frac*ymax:.0f}", 10, "end", "#666"))
    svg.append(polyline([(gx0 + t[i] / tmax * gw, gy0 + gh - lat[i] / ymax * gh)
                         for i in range(0, len(t), step)], "#dc2626", 0.8))
    svg.append(text(gx0 + gw / 2, qy + qh - 12, f"time (s), 0 … {tmax:.1f}", 11, "middle", "#666"))

    # Panel 3: histogram + stats
    hx, hy, hw, hh = 880, 50, 300, 390
    svg += frame(hx, hy, hw, hh, f"{what} distribution")
    sl = sorted(lat)
    sr = sorted(rtt)
    bins = 30
    edge = max(1.0, percentile(sl, 0.999) * 1.05)
    counts = [0] * bins
    for v in lat:
        counts[min(bins - 1, int(v / edge * bins))] += 1
    cmax = max(counts) or 1
    bx0, by0, bw, bh = hx + 20, hy + 40, hw - 40, 180
    for i, c in enumerate(counts):
        h = (math.log10(c + 1) / math.log10(cmax + 1)) * bh
        svg.append(f'<rect x="{bx0 + i*bw/bins:.1f}" y="{by0+bh-h:.1f}" width="{bw/bins-1:.1f}" '
                   f'height="{h:.1f}" fill="#dc2626" opacity="0.75"/>')
    svg.append(text(bx0, by0 + bh + 14, "0", 10, color="#666"))
    svg.append(text(bx0 + bw, by0 + bh + 14, f"{edge:.0f} µs (log count)", 10, "end", "#666"))
    stats = [
        f"cycles        {len(lat)}",
        f"{what.split()[-1]} avg   {sum(lat)/len(lat):.1f} µs",
        f"{what.split()[-1]} p99   {percentile(sl, 0.99):.1f} µs",
        f"{what.split()[-1]} p99.9 {percentile(sl, 0.999):.1f} µs",
        f"{what.split()[-1]} max   {sl[-1]:.1f} µs",
        f"round-trip avg {sum(rtt)/len(rtt):.1f} µs",
        f"round-trip max {sr[-1]:.1f} µs",
    ]
    for i, s in enumerate(stats):
        svg.append(text(hx + 20, by0 + bh + 40 + i * 18, s, 12))

    svg.append("</svg>")
    with open(out, "w") as f:
        f.write("\n".join(svg))
    print(f"wrote {out}")


if __name__ == "__main__":
    main()
