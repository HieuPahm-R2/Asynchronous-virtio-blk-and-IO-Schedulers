#!/usr/bin/env python3
"""PTO-40 (Lợi, tuần 6): kiểm queue command/merge (MOCK) + hồi quy + mutant.

Các bước (mỗi lần đổi cờ build đều make clean):
  1. build EXTRA_CFLAGS=-DIOQ_SELFTEST, boot CPUS=1 và CPUS=4; trên cùng log:
     oracle tests/cases/ioq_merge.py (D24, 20 ca + config) phải PASS, và hồi
     quy merge tắt: oracle tuần 4 (ioq_policy.py), I01 của Hiếu
     (ioq_deadline.py + ioq_policy_switch.py), SCAN tuần 3, FCFS tuần 2.
  2. mutant tests/mutants/mg-*.patch: git apply tạm, build, boot CPUS=1,
     oracle merge phải FAIL (EXPECTED_FAIL); luôn git apply -R trong finally.
  3. build production, kiểm hook test KHÔNG có trong kernel/kernel và
     production không chứa backend gộp (merge mặc định tắt).

Kết quả: results/week06/loi-pto40/<host>-<timestamp>/ (log, meta.json, summary.md).
Đây là test MOCK (driver giả 2 chain + 2 bounce, đồng hồ giả): không chứng
minh DMA thật. READ 2 block thật qua scheduler: scripts/check-week06-merge-real.py
trên nhánh ghép PTO-40 + PTO-41.

    python3 scripts/check-week06-loi.py
    python3 scripts/check-week06-loi.py --no-mutants
"""
from __future__ import annotations

import argparse
import datetime as dt
import importlib.util
import json
import platform
import re
import socket
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TEST_HOOKS = (r"\b(?:ioq_selftest|ioq_merge_selftest|io_queue_set_policy|"
              r"io_queue_set_scan_start_for_test|io_queue_set_submit_for_test|"
              r"io_queue_set_submit_merged_for_test|io_queue_set_clock_for_test)\b")
MERGED_BACKEND = r"\bvirtio_disk_try_submit_merged_read\b"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


H = load("week02_harness", ROOT / "scripts/check-week02-hoang.py")
MERGE = load("ioq_merge", ROOT / "tests/cases/ioq_merge.py")
POL = load("ioq_policy", ROOT / "tests/cases/ioq_policy.py")
SCAN = load("ioq_scan", ROOT / "tests/cases/ioq_scan.py")
FCFS = load("ioq_fcfs", ROOT / "tests/cases/ioq_fcfs.py")
I01_DL = load("ioq_deadline", ROOT / "tests/cases/ioq_deadline.py")
I01_SW = load("ioq_policy_switch", ROOT / "tests/cases/ioq_policy_switch.py")
TC = H.resolve_toolchain(None) if hasattr(H, "resolve_toolchain") else None


def out(cmd):
    return subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True).stdout.strip()


def build(outdir, mode, flag=None):
    if TC is not None:
        return H.build(outdir, mode, TC, flag)
    return H.build(outdir, mode, flag)


def boot_text(logpath, cpus):
    try:
        text, _ = H.boot(logpath, cpus)
        return text, True
    except RuntimeError:
        return logpath.read_text(errors="replace") if logpath.exists() else "", False


def oracle_errors(mod, text, label):
    fn = getattr(mod, "check", None)
    if fn is None:
        return [f"{label}: oracle không có check()"]
    res = fn(text)
    if isinstance(res, tuple):  # một số oracle trả (errors, info)
        res = res[0]
    return [f"{label}: {x}" for x in res]


def fcfs_errors(text):
    return [f"FCFS tuần 2: thiếu {p}" for p in FCFS.CASES[0]["expect"] if not re.search(p, text, re.M)]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--no-mutants", action="store_true")
    ap.add_argument("--results-dir", type=Path)
    args = ap.parse_args()

    gcc, nm = (TC["cc"], TC["nm"]) if TC else ("riscv64-linux-gnu-gcc", "riscv64-linux-gnu-nm")
    stamp = dt.datetime.now().astimezone().strftime("%Y%m%d-%H%M%S")
    outdir = (args.results_dir or ROOT / "results/week06/loi-pto40" / f"{socket.gethostname()}-{stamp}").resolve()
    outdir.mkdir(parents=True, exist_ok=False)
    meta = {
        "card": "PTO-40",
        "started_at": dt.datetime.now().astimezone().isoformat(),
        "machine": socket.gethostname(), "host": platform.platform(),
        "head": out(["git", "rev-parse", "HEAD"]),
        "branch": out(["git", "branch", "--show-current"]),
        "dirty": out(["git", "status", "--porcelain"]),
        "versions": {x: out([x, "--version"]).splitlines()[0] for x in (gcc, "qemu-system-riscv64")},
        "runs": [], "mutants": [],
    }
    (outdir / "source.patch").write_text(out(["git", "diff", "--binary", "HEAD"]) + "\n")
    errors = []
    try:
        build(outdir, "queue", "EXTRA_CFLAGS=-DIOQ_SELFTEST")
        for cpus in (1, 4):
            text, booted = boot_text(outdir / f"merge-cpus{cpus}.log", cpus)
            e = oracle_errors(MERGE, text, "merge D24")
            reg = oracle_errors(POL, text, "policy tuần 4") + oracle_errors(SCAN, text, "SCAN tuần 3") + \
                oracle_errors(I01_DL, text, "I01 deadline") + oracle_errors(I01_SW, text, "I01 switch") + \
                fcfs_errors(text)
            if not booted:
                e.append("boot/panic/timeout")
            status = "FAIL" if e or reg else "PASS"
            meta["runs"].append({"mode": "merge-mock", "cpus": cpus, "status": status,
                                 "merge_errors": e, "regression_errors": reg,
                                 "log": f"merge-cpus{cpus}.log"})
            print(f"merge mock cpus={cpus}: {'FAIL' if e else 'PASS'}; "
                  f"hồi quy merge tắt (tuần 2-4 + I01): {'FAIL' if reg else 'PASS'}", flush=True)
            errors += [f"cpus={cpus}: {x}" for x in e + reg]

        if not args.no_mutants:
            for patch in sorted((ROOT / "tests/mutants").glob("mg-*.patch")):
                name = patch.stem
                subprocess.run(["git", "apply", str(patch)], cwd=ROOT, check=True)
                try:
                    try:
                        build(outdir, name, "EXTRA_CFLAGS=-DIOQ_SELFTEST")
                        text, booted = boot_text(outdir / f"{name}-cpus1.log", 1)
                    except Exception as exc:  # mutant không build được = không phải negative control hợp lệ
                        text, booted = "", False
                        errors.append(f"mutant {name} build lỗi: {exc}")
                finally:
                    subprocess.run(["git", "apply", "-R", str(patch)], cwd=ROOT, check=True)
                e = MERGE.check(text)
                caught = bool(e)
                meta["mutants"].append({"name": name, "caught": caught, "first_errors": e[:3],
                                        "log": f"{name}-cpus1.log"})
                print(f"mutant {name}: {'EXPECTED_FAIL' if caught else 'NOT CAUGHT'}", flush=True)
                if not caught:
                    errors.append(f"mutant {name} không bị oracle bắt")
    except Exception as exc:
        errors.append(f"lỗi harness: {exc}")
    finally:
        try:
            build(outdir, "production")
            syms = out([nm, "kernel/kernel"])
            leaked = sorted(set(re.findall(TEST_HOOKS, syms)))
            meta["production_hooks_absent"] = not leaked
            meta["production_merged_backend"] = bool(re.search(MERGED_BACKEND, syms))
            if leaked:
                errors.append(f"hook test lọt vào production: {leaked}")
            if meta["production_merged_backend"]:
                errors.append("production có backend gộp: merge phải tắt mặc định")
        except Exception as exc:
            errors.append(f"build production lỗi: {exc}")
        meta["after_dirty"] = out(["git", "status", "--porcelain"])
        meta["finished_at"] = dt.datetime.now().astimezone().isoformat()
        meta["status"] = "FAIL" if errors else "PASS"
        meta["errors"] = errors
        (outdir / "meta.json").write_text(json.dumps(meta, indent=2, ensure_ascii=False) + "\n")
        lines = ["# PTO-40 queue command/merge (MOCK)\n", f"- Status: {meta['status']}",
                 f"- HEAD: `{meta['head']}` (dirty: {'có' if meta['dirty'] else 'không'})",
                 f"- Máy: {meta['machine']} / {meta['host']}",
                 f"- Toolchain: {meta['versions']}\n"]
        for r in meta["runs"]:
            lines.append(f"- merge-mock CPUS={r['cpus']}: {r['status']} "
                         f"(merge lỗi {len(r['merge_errors'])}, hồi quy lỗi {len(r['regression_errors'])}; {r['log']})")
        lines += [f"- mutant {m['name']}: {'EXPECTED_FAIL' if m['caught'] else 'NOT CAUGHT'} ({m['log']})"
                  for m in meta["mutants"]]
        lines.append(f"- production hooks absent: {meta.get('production_hooks_absent')}")
        lines.append(f"- production merged backend: {meta.get('production_merged_backend')}")
        lines.append("\nMOCK driver (2 chain, 2 bounce) + đồng hồ giả: không phải bằng chứng DMA thật.")
        if errors:
            lines.append("\n## Lỗi\n" + "\n".join(f"- {e}" for e in errors))
        (outdir / "summary.md").write_text("\n".join(lines) + "\n")
        print(f"{meta['status']}: {outdir}", flush=True)
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
