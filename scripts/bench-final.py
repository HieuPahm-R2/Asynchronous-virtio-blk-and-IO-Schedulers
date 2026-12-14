#!/usr/bin/env python3
"""Run 5-repetition benchmark across STOCK, FCFS, SCAN, DEADLINE (merge 1 & 4)
on sequential and random workloads via user-space `iobench`, and emit
results/bench/final/{raw.csv,summary.md,comparison.svg}.
"""
import csv
import math
import os
import re
import statistics
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tests"))
from qemu import QemuSession  # noqa: E402

OUT_DIR = ROOT / "results" / "bench" / "final"
REPS = 5
BLOCKS_PER_WORKER = 64  # 4 workers * 64 = 256 KiB per rep

CONFIGS = [
    ("seq", "fcfs", 1),
    ("seq", "fcfs", 4),
    ("seq", "scan", 1),
    ("seq", "scan", 4),
    ("seq", "deadline", 1),
    ("seq", "deadline", 4),
    ("rand", "fcfs", 1),
    ("rand", "fcfs", 4),
    ("rand", "scan", 1),
    ("rand", "scan", 4),
    ("rand", "deadline", 1),
    ("rand", "deadline", 4),
]

LINE_RE = re.compile(
    r"IOBENCH policy=(\S+) merge=(\d+) workload=(\S+) blocks=(\d+) "
    r"elapsed_us=(\d+) kib_s=(\d+) children=(\d+) cmds=(\d+) "
    r"merged_cmds=(\d+) merged_blks=(\d+) cmd_red_pct=([\d.]+) "
    r"lat_mean_us=(\d+) errors=(\d+)"
)


def run_all():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    rows = []

    with QemuSession(cpus=4).start() as q:
        q.wait_boot(timeout=30)
        # Warm-up 1 run
        off = len(q.raw)
        q.send(f"iobench seq fcfs 4 {BLOCKS_PER_WORKER}")
        q.expect([r"IOBENCH policy=FCFS"], timeout=60, since=off)

        for rep in range(1, REPS + 1):
            for wl, pol, merge in CONFIGS:
                cmd = f"iobench {wl} {pol} {merge} {BLOCKS_PER_WORKER}"
                off = len(q.raw)
                q.send(cmd)
                m_out = q.expect([r"IOBENCH policy=\S+ .*errors=\d+"], timeout=60, since=off)
                m = LINE_RE.search(m_out)
                if not m:
                    raise RuntimeError(f"Failed to parse IOBENCH line: {m_out!r}")
                row = {
                    "rep": rep,
                    "policy": m.group(1),
                    "merge": int(m.group(2)),
                    "workload": m.group(3),
                    "blocks": int(m.group(4)),
                    "elapsed_us": int(m.group(5)),
                    "kib_s": int(m.group(6)),
                    "children": int(m.group(7)),
                    "cmds": int(m.group(8)),
                    "merged_cmds": int(m.group(9)),
                    "merged_blks": int(m.group(10)),
                    "cmd_red_pct": float(m.group(11)),
                    "lat_mean_us": int(m.group(12)),
                    "errors": int(m.group(13)),
                }
                if row["errors"] != 0:
                    raise RuntimeError(f"Non-zero errors in {row}")
                rows.append(row)
                print(
                    f"[rep {rep}/{REPS}] {row['workload']:4s} {row['policy']:8s} "
                    f"m={row['merge']} -> {row['kib_s']:4d} KiB/s, "
                    f"lat={row['lat_mean_us']:4d} us, red={row['cmd_red_pct']:4.1f}%",
                    flush=True,
                )

    csv_path = OUT_DIR / "raw.csv"
    with open(csv_path, "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        w.writeheader()
        w.writerows(rows)

    # Aggregate mean +/- std
    summary = []
    for wl, pol, merge in CONFIGS:
        pol_u = pol.upper()
        sub = [
            r for r in rows
            if r["workload"] == wl and r["policy"] == pol_u and r["merge"] == merge
        ]
        kib_mean = statistics.mean(r["kib_s"] for r in sub)
        kib_std = statistics.stdev(r["kib_s"] for r in sub) if len(sub) > 1 else 0.0
        lat_mean = statistics.mean(r["lat_mean_us"] for r in sub)
        lat_std = statistics.stdev(r["lat_mean_us"] for r in sub) if len(sub) > 1 else 0.0
        red_mean = statistics.mean(r["cmd_red_pct"] for r in sub)
        cmds_mean = statistics.mean(r["cmds"] for r in sub)
        summary.append(
            {
                "workload": wl,
                "policy": pol_u,
                "merge": merge,
                "kib_mean": kib_mean,
                "kib_std": kib_std,
                "lat_mean": lat_mean,
                "lat_std": lat_std,
                "red_mean": red_mean,
                "cmds_mean": cmds_mean,
            }
        )

    sha = subprocess.check_output(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT).decode().strip()
    md_lines = [
        "# ET4290 Final User-Space Benchmark Summary (CPUS=4, 5 reps/point)",
        "",
        f"- Git base SHA: `{sha}`",
        f"- Repetitions per configuration: `{REPS}` (after 1 warm-up)",
        f"- Workload size: `4 workers × {BLOCKS_PER_WORKER} blocks = {4 * BLOCKS_PER_WORKER} KiB/rep`",
        "- Timer: QEMU `virt` `rdtime` (10 MHz), errors = `0` across all runs",
        "",
        "| Workload | Policy | Merge | Throughput (KiB/s, mean ± std) | Mean Latency (µs, mean ± std) | Commands (mean) | Command Reduction (%) |",
        "| :--- | :--- | :---: | ---: | ---: | ---: | ---: |",
    ]
    for s in summary:
        md_lines.append(
            f"| {s['workload']} | {s['policy']} | {s['merge']} | "
            f"{s['kib_mean']:.1f} ± {s['kib_std']:.1f} | "
            f"{s['lat_mean']:.1f} ± {s['lat_std']:.1f} | "
            f"{s['cmds_mean']:.1f} | {s['red_mean']:.1f}% |"
        )
    (OUT_DIR / "summary.md").write_text("\n".join(md_lines) + "\n", encoding="utf-8")

    # Generate clean SVG bar chart comparing throughput & command reduction
    write_svg(OUT_DIR / "comparison.svg", summary)
    print(f"\nSaved: {csv_path}, {OUT_DIR / 'summary.md'}, {OUT_DIR / 'comparison.svg'}")


def write_svg(path: Path, summary):
    w, h = 920, 420
    pad_l, pad_r, pad_t, pad_b = 70, 30, 55, 95
    plot_w = w - pad_l - pad_r
    plot_h = h - pad_t - pad_b
    max_kib = max(s["kib_mean"] + s["kib_std"] for s in summary) * 1.15
    bar_w = plot_w / len(summary) * 0.62
    step = plot_w / len(summary)

    colors = {1: "#4c78a8", 4: "#f58518"}
    parts = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="{h}" viewBox="0 0 {w} {h}">',
        '<rect width="100%" height="100%" fill="#ffffff"/>',
        '<text x="460" y="28" text-anchor="middle" font-family="sans-serif" font-size="16" font-weight="bold" fill="#222">'
        'ET4290 I/O Scheduler &amp; Merge Throughput (CPUS=4, 5 reps, mean ± std)</text>',
        '<rect x="650" y="38" width="12" height="12" fill="#4c78a8"/>'
        '<text x="667" y="49" font-family="sans-serif" font-size="12" fill="#333">Merge OFF (1)</text>',
        '<rect x="770" y="38" width="12" height="12" fill="#f58518"/>'
        '<text x="787" y="49" font-family="sans-serif" font-size="12" fill="#333">Merge ON (4)</text>',
    ]
    # Grid lines
    for i in range(5):
        val = max_kib * i / 4
        y = pad_t + plot_h - (plot_h * i / 4)
        parts.append(f'<line x1="{pad_l}" y1="{y:.1f}" x2="{w - pad_r}" y2="{y:.1f}" stroke="#e0e0e0"/>')
        parts.append(
            f'<text x="{pad_l - 8}" y="{y + 4:.1f}" text-anchor="end" font-family="sans-serif" font-size="11" fill="#555">{val:.0f}</text>'
        )
    parts.append(
        f'<text x="18" y="{pad_t + plot_h / 2:.1f}" text-anchor="middle" font-family="sans-serif" font-size="12" fill="#333" '
        f'transform="rotate(-90 18 {pad_t + plot_h / 2:.1f})">Throughput (KiB/s)</text>'
    )
    for idx, s in enumerate(summary):
        cx = pad_l + idx * step + step / 2
        bh = (s["kib_mean"] / max_kib) * plot_h
        y = pad_t + plot_h - bh
        c = colors[s["merge"]]
        parts.append(f'<rect x="{cx - bar_w / 2:.1f}" y="{y:.1f}" width="{bar_w:.1f}" height="{bh:.1f}" fill="{c}"/>')
        # Error bar
        eh = (s["kib_std"] / max_kib) * plot_h
        parts.append(f'<line x1="{cx:.1f}" y1="{y - eh:.1f}" x2="{cx:.1f}" y2="{y + eh:.1f}" stroke="#222" stroke-width="1.5"/>')
        parts.append(f'<line x1="{cx - 4:.1f}" y1="{y - eh:.1f}" x2="{cx + 4:.1f}" y2="{y - eh:.1f}" stroke="#222" stroke-width="1.5"/>')
        parts.append(f'<line x1="{cx - 4:.1f}" y1="{y + eh:.1f}" x2="{cx + 4:.1f}" y2="{y + eh:.1f}" stroke="#222" stroke-width="1.5"/>')
        # Reduction label above bar
        if s["red_mean"] > 0:
            parts.append(
                f'<text x="{cx:.1f}" y="{y - eh - 5:.1f}" text-anchor="middle" font-family="sans-serif" font-size="10" fill="#b44">-{s["red_mean"]:.0f}%</text>'
            )
        lbl1 = f"{s['policy'][:4]} m{s['merge']}"
        lbl2 = s["workload"]
        parts.append(f'<text x="{cx:.1f}" y="{pad_t + plot_h + 18}" text-anchor="middle" font-family="sans-serif" font-size="10" fill="#222">{lbl1}</text>')
        parts.append(f'<text x="{cx:.1f}" y="{pad_t + plot_h + 32}" text-anchor="middle" font-family="sans-serif" font-size="10" fill="#666">{lbl2}</text>')

    parts.append(f'<line x1="{pad_l}" y1="{pad_t + plot_h}" x2="{w - pad_r}" y2="{pad_t + plot_h}" stroke="#333"/>')
    parts.append(f'<line x1="{pad_l}" y1="{pad_t}" x2="{pad_l}" y2="{pad_t + plot_h}" stroke="#333"/>')
    parts.append("</svg>")
    path.write_text("\n".join(parts) + "\n", encoding="utf-8")


if __name__ == "__main__":
    run_all()
