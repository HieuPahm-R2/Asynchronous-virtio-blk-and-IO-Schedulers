#!/usr/bin/env python3
"""PTO-40 x PTO-41 (Lợi, nhánh ghép tuần 6): READ gộp THẬT đi qua scheduler.

Khác check-week06-hoang.py (nhóm child dựng sẵn, gọi thẳng driver): ở đây
request đi qua aio_read_submit(), queue PTO-40 tự gộp append/prepend, policy
chọn command và dispatcher gọi backend PTO-41. Mỗi boot (1 và 4 vCPU) chạy 8 ca
trên bản sao fs.img có fixture 32 block cuối, cắt 4 block cuối (capacity 1996):

  fcfs-2block        mốc đầu: 1 command 2 child, 1 avail + 1 used entry
  fcfs-prepend3      prepend + append -> 1 command 3 block
  fcfs-limit4        5 block liền kề -> [4] + [1]
  scan-2block        SCAN trên command (vị trí UP = start, head sau = end)
  deadline-2block    DEADLINE: POSITION theo start; lệnh gộp EAGAIN rồi phát sau
  cap-guard          không gộp qua capacity: 1994-1995 DONE, 1996 EIO
  cap-guard-reverse biên capacity khi block ngoài biên đến trước
  device-error-fanout bỏ biên có chủ ý: lệnh 1995-1996 lỗi thiết bị -> 2 child EIO

Expected (thứ tự DISPATCH, nhóm command, checksum FNV-1a từng child, EIO) tính
từ spec D24 + fixture ở file này, không lấy từ trace kernel. Kết thúc bằng
build mặc định và kiểm production không có backend gộp/hook test.

    python3 scripts/check-week06-merge-real.py --outdir /tmp/pto40-real
"""
import argparse
import json
import re
import runpy
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
H = runpy.run_path(str(ROOT / "scripts/check-week02-hoang.py"))
FSSIZE = 2000
FIX = FSSIZE - 32
CAP = FSSIZE - 4
B1, B2 = FIX + 0, FIX + 6
LEAK = (r"\b(?:virtio_disk_try_submit_merged_read|\w*merge_selftest|\w*merge_test_\w+|"
        r"io_merge_sched_selftest|ioq_merge_selftest|ioq_test_merge_limit_locked|io_queue_set_submit_merged_for_test)\b")

# (tên, policy, nhóm submit, command trong queue [(start, n)], thứ tự DISPATCH [(blk, n)], block EIO)
CASES = [
    ("fcfs-2block", 0, [FIX + 8, FIX + 9], [(FIX + 8, 2)],
     [(B1, 1), (B2, 1), (FIX + 8, 2)], set()),
    ("fcfs-prepend3", 0, [FIX + 11, FIX + 10, FIX + 12], [(FIX + 10, 3)],
     [(B1, 1), (B2, 1), (FIX + 10, 3)], set()),
    ("fcfs-limit4", 0, [FIX + 13, FIX + 14, FIX + 15, FIX + 16, FIX + 17],
     [(FIX + 13, 4), (FIX + 17, 1)], [(B1, 1), (B2, 1), (FIX + 13, 4), (FIX + 17, 1)], set()),
    # Vào SCAN: head = block cuối của lần dispatch trước (FIX+17), chiều UP.
    ("scan-2block", 1, [FIX + 20, FIX + 21, FIX + 4], [(FIX + 20, 2), (FIX + 4, 1)],
     [(B1, 1), (B2, 1), (FIX + 20, 2), (FIX + 4, 1)], set()),
    ("deadline-2block", 2, [FIX + 24, FIX + 25, FIX + 2], [(FIX + 24, 2), (FIX + 2, 1)],
     [(B1, 1), (B2, 1), (FIX + 2, 1), (FIX + 24, 2)], set()),
    ("cap-guard", 0, [FSSIZE - 6, FSSIZE - 5, FSSIZE - 4], [(FSSIZE - 6, 2), (FSSIZE - 4, 1)],
     [(B1, 1), (B2, 1), (FSSIZE - 6, 2), (FSSIZE - 4, 1)], {FSSIZE - 4}),
    ("cap-guard-reverse", 0, [CAP, CAP - 1], [(CAP, 1), (CAP - 1, 1)],
     [(B1, 1), (B2, 1), (CAP, 1), (CAP - 1, 1)], {CAP}),
    ("device-error-fanout", 0, [FSSIZE - 5, FSSIZE - 4], [(FSSIZE - 5, 2)],
     [(B1, 1), (B2, 1), (FSSIZE - 5, 2)], {FSSIZE - 5, FSSIZE - 4}),
]


def fnv(block):
    h = 2166136261
    for j in range(1024):
        h = ((h ^ ((block * 17 + j * 31 + (j // 256) * 7) % 256)) * 16777619) % (1 << 32)
    return h


def expected_lines():
    out = []
    for name, pol, group, cmds, order, eio in CASES:
        for k, (s, n) in enumerate(cmds):
            out.append(f"IO-MSCHED: {name} Q k={k} start={s} n={n}")
        for blk in [B1, B2] + group:
            # Lệnh gộp lỗi thì mọi child EIO, kể cả block nằm trong thiết bị.
            if blk in eio:
                out.append(f"IO-MSCHED: {name} child block={blk} result=EIO")
            else:
                out.append(f"IO-MSCHED: {name} child block={blk} result=DONE fnv1a={fnv(blk):x}")
        for blk, n in order:
            out.append(f"IO-MSCHED: {name} D pol={pol} blk={blk} n={n} fb=0")
        merged = sum(1 for _, n in cmds if n >= 2)
        pub = 2 + len(cmds)
        out.append(f"IO-MSCHED: {name} published={pub} used={pub} merged={merged} PASS")
    return out


def verify(serial):
    got = [ln.strip() for ln in serial.replace("\r", "").splitlines() if ln.startswith("IO-MSCHED:")]
    exp = expected_lines()
    tail = [g for g in got if " drain " in g or g == "IO-MSCHED: PASS" or "FAIL" in g]
    body = [g for g in got if g not in tail]
    errors = []
    capacity_line = f"IO-CAPACITY: block_limit={CAP} last_valid={CAP - 1} first_outside={CAP}"
    if capacity_line not in serial.splitlines():
        errors.append("missing virtio-derived capacity")
    for i in range(max(len(exp), len(body))):
        e = exp[i] if i < len(exp) else "<hết>"
        g = body[i] if i < len(body) else "<hết>"
        if e != g:
            errors.append(f"dòng {i}: expected '{e}' got '{g}'")
            break
    if not any(re.fullmatch(r"IO-MSCHED: drain done=\d+ error=\d+ released=\d+ free_req=16 "
                            r"free_desc=8 free_bounce=2", g) for g in tail):
        errors.append("thiếu dòng drain free_req=16 free_desc=8 free_bounce=2")
    if "IO-MSCHED: PASS" not in tail or "IO-USER-TEST: PASS (rc=0)" not in serial:
        errors.append("thiếu IO-MSCHED: PASS / IO-USER-TEST: PASS")
    if any("FAIL" in g for g in tail):
        errors.append("kernel in FAIL")
    return errors


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--outdir", type=Path, required=True)
    ap.add_argument("--toolprefix")
    args = ap.parse_args()
    out = args.outdir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    tc = H["resolve_toolchain"](args.toolprefix)
    ev = {
        "card": "PTO-40 x PTO-41",
        "source_commit": H["output"](["git", "rev-parse", "HEAD"]),
        "source_tree_dirty": bool(H["output"](["git", "status", "--porcelain"])),
        "qemu": H["output"](["qemu-system-riscv64", "--version"]).splitlines()[0],
        "gcc": H["output"]([tc["cc"], "--version"]).splitlines()[0],
        "boots": [], "errors": [],
    }
    status = "PASS"
    try:
        ev["test_build"] = H["build"](out, "msched", tc, "IO_MERGE_SCHED_SELFTEST=1")
        for cpus in (1, 4):
            log = out / f"msched-cpu{cpus}.log"
            try:
                serial, boot = H["boot"](log, cpus, hw=True, trim_tail_blocks=4)
                ev["boots"].append(boot)
            except RuntimeError as exc:
                serial = log.read_text(errors="replace") if log.exists() else ""
                ev["errors"].append(f"cpu{cpus}: boot {exc}")
            errs = verify(serial)
            ev["errors"] += [f"cpu{cpus}: {e}" for e in errs]
            print(f"PTO-40xPTO-41 sched-merge {cpus} vCPU: {'FAIL' if errs else 'PASS'} "
                  f"({len(CASES)} ca, {sum(2 + len(c[2]) for c in CASES)} child)", flush=True)
            for e in errs[:5]:
                print("   ", e)
    finally:
        ev["production_build"] = H["build"](out, "production", tc)
        syms = H["output"]([tc["nm"], "kernel/kernel"])
        leaked = sorted(set(re.findall(LEAK + "|" + H["HOOK_REGEX"], syms)))
        if leaked:
            ev["errors"].append(f"production chứa backend gộp/hook test: {leaked}")
        print(f"production: backend gộp/hook test vắng = {not leaked}", flush=True)
    if ev["errors"]:
        status = "FAIL"
    ev["status"] = status
    (out / "manifest.json").write_text(json.dumps(ev, indent=2, ensure_ascii=False) + "\n")
    print(f"{status}: {out}")
    return 0 if status == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
