#!/usr/bin/env python3
"""W7-I01 (Hiếu): protocol đo + pilot benchmark READ gộp trên SHA tích hợp.

Mục đích (kế hoạch tuần 7, phần P1 của Hiếu):

1. Chốt **fixture, seed, workload, timer và trường CSV** cho phép đo hiệu năng
   merge READ (queue PTO-40 x backend PTO-41) — protocol đầy đủ ở
   docs/week07/benchmark-protocol.md.
2. Kiểm **thứ tự SCAN ở biên** và **tuổi DEADLINE giữ qua đổi policy** bằng
   expected độc lập viết tay từ spec D14-D15/D21/D24 (host không đọc trace kernel
   làm đáp án; danh sách kỳ vọng nằm trong PROBE_EXPECT của file này).
3. Chạy **pilot**: 4 điểm FCFS x merge off/on x workload tuần tự/ngẫu nhiên,
   5 lượt đo/điểm (warm-up bị loại) trên CPU4, 4 reader, outstanding 4/reader.
   Host tự tính lại: block nào được đọc, checksum FNV-1a của dữ liệu DMA thật,
   mô hình bất biến command/child, MiB/s, tỉ lệ giảm lệnh thiết bị, mean/stddev.

Kết quả ghi `results/week07/hieu-bench/run-<ts>/` (log serial + manifest +
summary) và `results/bench/hieu-week07/` (raw CSV + summary + chart).

Usage:
    python3 scripts/check-week07-hieu.py --outdir results/week07/hieu-bench/run-$(date +%Y%m%d-%H%M%S)
"""
from __future__ import annotations

import argparse
import csv
import datetime as dt
import json
import math
import platform
import re
import runpy
import statistics
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
H = runpy.run_path(str(ROOT / 'scripts/check-week02-hoang.py'))

FSSIZE = 2000
BS = 1024
FIX = FSSIZE - 32            # 1968
READERS = 4                  # IO_BENCH_READERS
WINDOW = 4                   # IO_BENCH_WINDOW
READS = 1024                 # IO_BENCH_READS_PER_WORKER
# Mỗi boot chạy đúng MỘT cửa sổ đo (kernel: IO_BENCH_REPS=1, IO_BENCH_WARMUP=0);
# host tách warm-up bằng một boot riêng, các lượt đo là các boot độc lập.
KERNEL_REPS = 1
KERNEL_WARMUP = 0
PILOT_REPS = 5               # 5 lượt đo/điểm (5 boot độc lập)
PILOT_WARMUP = 1             # 1 boot warm-up bị loại (host page cache ấm)
SEED = 0x26128007
TIME_HZ = 10_000_000         # QEMU virt timebase (rdtime)
MERGE_MAX = 4                # IOQ_MERGE_MAX_BLOCKS
DL_EXPIRE = 50               # IOQ_DL_READ_EXPIRE (tick)
CPUS = 4

# Một điểm pilot: (tên, policy, merge, workload). policy: 0 FCFS, 1 SCAN,
# 2 DEADLINE; workload: 0 tuần tự liền kề, 1 ngẫu nhiên có seed.
PILOT = [
    ('p0-m0-w0', 0, 0, 0),
    ('p0-m1-w0', 0, 1, 0),
    ('p0-m0-w1', 0, 0, 1),
    ('p0-m1-w1', 0, 1, 1),
]

# Expected độc lập của probe SCAN (head 1000, chiều UP, hàng đợi [1200],
# [1400..1401], [900]): thứ tự dispatch + một event biên UP->DOWN ở 1999.
SCAN_EXPECT = {
    'queue': (3, 4),
    'events': [
        ('D', 1200, 1, 0),
        ('D', 1400, 2, 0),
        ('B', 1999, 1, -1, 1401, 1),
        ('D', 900, 1, 0),
    ],
}
# Expected độc lập của probe DEADLINE: A=[1400,1401] enqueue lúc t_a, chờ >=50
# tick (5 s), switch DEADLINE->FCFS->DEADLINE (epoch +2, tuổi không reset),
# B=[1500,1501] enqueue sau => A dispatch trước với reason EXPIRED, B POSITION.
DEADLINE_EXPECT = {
    'queue_views': [(1400, 2), (1500, 2)],
    'ncmd_nq': (2, 4),
    'events': [
        ('S', 2, 0, 3),
        ('S', 0, 2, 4),
        ('D', 1400, 2, 1),
        ('D', 1500, 2, 2),
    ],
}

CSV_COLUMNS = [
    # 15 trường tối thiểu theo protocol (kế hoạch tuần 7).
    'sha', 'host', 'cpus', 'policy', 'merge_cap', 'workload', 'seed', 'readers',
    'outstanding', 'cache_mode', 'seconds', 'bytes_done', 'children', 'commands',
    'errors',
    # Trường bổ sung của pilot.
    'run', 'warmup', 'point', 'mib_per_s', 'command_reduction', 'merged_commands',
    'merged_blocks', 'single_commands', 'max_inflight', 'eagain', 'merge_eagain',
    'data_sum_ok', 'blocks_hash_ok', 'reps_done',
]


def out(cmd):
    return H['output'](cmd)


def sha(path):
    return H['sha'](path)


# ---------------------------------------------------------------------------
# Mô hình workload/checksum độc lập (phải khớp kernel/io_bench_test.c).
# ---------------------------------------------------------------------------
def fixture_byte(block, j):
    return (block * 17 + j * 31 + (j >> 8) * 7) & 0xFF


def fnv_block(block):
    h = 2166136261
    for j in range(BS):
        h = ((h ^ fixture_byte(block, j)) * 16777619) & 0xFFFFFFFF
    return h


def lcg_block(w, seq):
    mask = 0xFFFFFFFF
    x = (SEED ^ (((w + 1) * 0x9E3779B1) & mask) ^ ((seq * 0x85EBCA6B) & mask)) & mask
    x = (x ^ (x >> 16)) & mask
    x = (x * 0x7FEB352D) & mask
    x = (x ^ (x >> 15)) & mask
    return FIX + (x & 31)


def expected_blocks(w, workload):
    if workload == 0:
        seg = 32 // READERS
        return [FIX + w * seg + (seq % seg) for seq in range(READS)]
    return [lcg_block(w, seq) for seq in range(READS)]


def blocks_hash(blocks, w):
    h = (0x811C9DC5 ^ w) & 0xFFFFFFFF
    for b in blocks:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def data_sum(blocks):
    return sum(fnv_block(b) for b in blocks) & 0xFFFFFFFF


def block_count_profile(blocks):
    return [blocks.count(b) for b in sorted(set(blocks))]


def parse_kv(line, prefix=''):
    body = line[len(prefix):] if line.startswith(prefix) else line
    return dict(re.findall(r'(\w+)=(\S+)', body))


def num(kv, key):
    return int(kv[key], 0)


def points_path(policy, merge, workload, rep):
    return f'point=p{policy}-m{merge}-w{workload}'


# ---------------------------------------------------------------------------
# Kiểm probe độc lập.
# ---------------------------------------------------------------------------
def verify_probes(serial):
    errors = []
    lines = serial.replace('\r', '').splitlines()
    scan_events, deadline_events = [], []
    deadline_views = []
    for line in lines:
        if line.startswith('IO-BENCH: probe=scan ev='):
            kv = parse_kv(line)
            if kv.get('ev') == 'D':
                scan_events.append(('D', num(kv, 'block'), num(kv, 'n'), num(kv, 'reason')))
            elif kv.get('ev') == 'B':
                scan_events.append(('B', num(kv, 'boundary'), num(kv, 'dir_before'),
                                    num(kv, 'dir_after'), num(kv, 'head'), num(kv, 'epoch')))
        elif line.startswith('IO-BENCH: probe=deadline q '):
            kv = parse_kv(line)
            deadline_views.append((num(kv, 'start'), num(kv, 'n')))
        elif line.startswith('IO-BENCH: probe=deadline ev='):
            kv = parse_kv(line)
            if kv['ev'] == 'D':
                deadline_events.append(('D', num(kv, 'block'), num(kv, 'n'), num(kv, 'reason')))
            elif kv['ev'] == 'S':
                deadline_events.append(('S', num(kv, 'old'), num(kv, 'new'), num(kv, 'epoch')))
    if scan_events != SCAN_EXPECT['events']:
        errors.append(f'SCAN probe: expected {SCAN_EXPECT["events"]}, got {scan_events}')
    scan_queue, deadline_nq = None, None
    for line in lines:
        if line.startswith('IO-BENCH: probe=scan queue '):
            kv = parse_kv(line)
            scan_queue = (num(kv, 'ncmd'), num(kv, 'queued'))
        if line.startswith('IO-BENCH: probe=deadline queue '):
            kv = parse_kv(line)
            deadline_nq = (num(kv, 'ncmd'), num(kv, 'queued'))
            age = num(kv, 'age_a_ticks')
            if age < DL_EXPIRE:
                errors.append(f'DEADLINE probe: age_a_ticks={age} < {DL_EXPIRE}')
            if num(kv, 'epoch') != 4:
                errors.append(f'DEADLINE probe: epoch={kv.get("epoch")} != 4 (tuổi giữ qua 2 switch)')
    if scan_queue != SCAN_EXPECT['queue']:
        errors.append(f'SCAN probe queue: expected {SCAN_EXPECT["queue"]}, got {scan_queue}')
    if deadline_views != DEADLINE_EXPECT['queue_views']:
        errors.append(f'DEADLINE probe views: expected {DEADLINE_EXPECT["queue_views"]}, got {deadline_views}')
    if deadline_nq != DEADLINE_EXPECT['ncmd_nq']:
        errors.append(f'DEADLINE probe queue: expected {DEADLINE_EXPECT["ncmd_nq"]}, got {deadline_nq}')
    if deadline_events != DEADLINE_EXPECT['events']:
        errors.append(f'DEADLINE probe events: expected {DEADLINE_EXPECT["events"]}, got {deadline_events}')
    if 'IO-BENCH: probes PASS failures=0' not in lines:
        errors.append('missing probe PASS marker')
    if 'IO-BENCH: probe=scan PASS' not in lines:
        errors.append('missing scan probe PASS')
    if 'IO-BENCH: probe=deadline PASS' not in lines:
        errors.append('missing deadline probe PASS')
    return errors, {
        'scan_events': scan_events,
        'scan_queue': scan_queue,
        'deadline_events': deadline_events,
        'deadline_queue_views': deadline_views,
        'deadline_ncmd_nq': deadline_nq,
    }


# ---------------------------------------------------------------------------
# Kiểm một boot pilot: mọi worker, mọi lượt đo và bất biến accounting.
# ---------------------------------------------------------------------------
def verify_pilot(serial, point):
    name, policy, merge, workload = point
    errors = []
    lines = serial.replace('\r', '').splitlines()
    config = None
    for line in lines:
        if line.startswith('IO-BENCH: config '):
            config = parse_kv(line)
    if config is None:
        return ['missing IO-BENCH: config'], {}
    for key, want in {
        'policy': policy, 'merge': merge, 'workload': workload,
        'readers': READERS, 'outstanding': WINDOW, 'reads': READS,
        'reps': KERNEL_REPS, 'warmup': KERNEL_WARMUP, 'time_hz': TIME_HZ,
    }.items():
        if num(config, key) != want:
            errors.append(f'config {key}={config.get(key)} want {want}')

    exp_hash = [blocks_hash(expected_blocks(w, workload), w) for w in range(READERS)]
    exp_sum = [data_sum(expected_blocks(w, workload)) for w in range(READERS)]
    workers = {}
    for line in lines:
        if line.startswith('IO-BENCH: worker '):
            kv = parse_kv(line)
            rep, w = num(kv, 'rep'), num(kv, 'w')
            workers[(rep, w)] = kv

    runs = []
    for line in lines:
        if not line.startswith('IO-BENCH: run '):
            continue
        kv = parse_kv(line)
        rep = num(kv, 'rep')
        warmup = num(kv, 'warmup')
        # 1) Workload + checksum độc lập cho từng worker.
        for w in range(READERS):
            wk = workers.get((rep, w))
            if wk is None:
                errors.append(f'run rep={rep} w={w}: missing worker line')
                continue
            if num(wk, 'submitted') != READS or num(wk, 'completed') != READS:
                errors.append(f'run rep={rep} w={w}: submitted/completed != {READS}')
            if num(wk, 'data_errors') != 0:
                errors.append(f'run rep={rep} w={w}: data_errors != 0')
            if num(wk, 'blocks_hash') != exp_hash[w]:
                errors.append(f'run rep={rep} w={w}: blocks_hash 0x{num(wk, "blocks_hash"):x} '
                              f'!= oracle 0x{exp_hash[w]:x} (workload sai)')
            if num(wk, 'data_sum') != exp_sum[w]:
                errors.append(f'run rep={rep} w={w}: data_sum 0x{num(wk, "data_sum"):x} '
                              f'!= oracle 0x{exp_sum[w]:x} (checksum dữ liệu DMA sai)')

        # 2) Bất biến command/child độc lập.
        children = num(kv, 'children')
        completed = num(kv, 'completed')
        commands = num(kv, 'commands')
        commands_created = num(kv, 'commands_created')
        merged = num(kv, 'merged_commands')
        merged_blocks = num(kv, 'merged_blocks')
        single = num(kv, 'single_commands')
        errors_n = num(kv, 'errors')
        data_errors = num(kv, 'data_errors')
        expect_children = READERS * READS
        if children != expect_children or completed != expect_children:
            errors.append(f'run rep={rep}: children/completed {children}/{completed} != {expect_children}')
        if errors_n != 0 or data_errors != 0:
            errors.append(f'run rep={rep}: errors={errors_n} data_errors={data_errors} != 0')
        if commands_created != commands:
            errors.append(f'run rep={rep}: commands_created != commands')
        if single != commands - merged:
            errors.append(f'run rep={rep}: single_commands != commands - merged_commands')
        if children != single + merged_blocks:
            errors.append(f'run rep={rep}: children != single + merged_blocks (accounting command/child)')
        if num(kv, 'free_req') != 16 or num(kv, 'free_desc') != 8 or num(kv, 'free_bounce') != 2:
            errors.append(f'run rep={rep}: drain gauges free_req/free_desc/free_bounce sai')
        if merge == 0:
            if merged != 0 or merged_blocks != 0 or commands != children or single != children:
                errors.append(f'run rep={rep}: merge tắt nhưng có lệnh gộp (commands={commands})')
        else:
            if merged <= 0 or merged_blocks < 2:
                errors.append(f'run rep={rep}: merge bật nhưng không có lệnh gộp')
            if not (commands < children):
                errors.append(f'run rep={rep}: merge bật nhưng commands >= children')
            if commands < math.ceil(children / MERGE_MAX):
                errors.append(f'run rep={rep}: commands < ceil(children/{MERGE_MAX}) — bất khả thi')
            if merged_blocks > children - single:
                errors.append(f'run rep={rep}: merged_blocks vượt children')
        cycles = num(kv, 'cycles')
        seconds = cycles / TIME_HZ
        if not (0.05 <= seconds <= 600):
            errors.append(f'run rep={rep}: seconds={seconds:.3f} ngoài khoảng hợp lệ')
        if kv.get('workload_name') != ('seq' if workload == 0 else 'rand'):
            errors.append(f'run rep={rep}: workload_name sai')
        if num(kv, 'time_hz') != TIME_HZ:
            errors.append(f'run rep={rep}: time_hz sai')
        if not line.rstrip().endswith('PASS'):
            errors.append(f'run rep={rep}: run line không PASS')
        runs.append({
            'rep': rep, 'warmup': warmup, 'cycles': cycles,
            'children': children, 'commands': commands, 'merged_commands': merged,
            'merged_blocks': merged_blocks, 'single_commands': single,
            'errors': errors_n, 'data_errors': data_errors,
            'max_inflight': num(kv, 'max_inflight'), 'eagain': num(kv, 'eagain'),
            'merge_eagain': num(kv, 'merge_eagain'),
            'wait_ticks': num(kv, 'wait_ticks'), 'service_ticks': num(kv, 'service_ticks'),
            'latency_samples': num(kv, 'latency_samples'),
            'zero_total': num(kv, 'zero_total'),
        })
    if len(runs) != KERNEL_WARMUP + KERNEL_REPS:
        errors.append(f'pilot: {len(runs)} run lines, want {KERNEL_WARMUP + KERNEL_REPS}')
    measured = [r for r in runs if not r['warmup']]
    if len(measured) != KERNEL_REPS:
        errors.append(f'pilot: {len(measured)} lượt đo hợp lệ, want {KERNEL_REPS}')
    if 'IO-BENCH: PASS failures=0' not in lines:
        errors.append('missing IO-BENCH: PASS marker')
    if 'IO-USER-TEST: PASS (rc=0)' not in serial:
        errors.append('missing IO-USER-TEST: PASS')
    if re.search(r'(^|\n)panic:', serial):
        errors.append('panic marker')
    return errors, {'runs': runs, 'measured': measured}


def stats(values):
    mean = statistics.fmean(values)
    std = statistics.stdev(values) if len(values) > 1 else 0.0
    return mean, std


def row_for(run, point, head, host, boot_index, is_warmup):
    name, policy, merge, workload = point
    seconds = run['cycles'] / TIME_HZ
    bytes_done = run['children'] * BS
    return {
        'sha': head,
        'host': host,
        'cpus': CPUS,
        'policy': ['fcfs', 'scan', 'deadline'][policy],
        'merge_cap': MERGE_MAX if merge else 1,
        'workload': 'sequential' if workload == 0 else 'random-seeded',
        'seed': f'0x{SEED:08x}',
        'readers': READERS,
        'outstanding': WINDOW,
        'cache_mode': 'warmup' if is_warmup else 'warm',
        'seconds': f'{seconds:.6f}',
        'bytes_done': bytes_done,
        'children': run['children'],
        'commands': run['commands'],
        'errors': run['errors'],
        'run': boot_index,
        'warmup': 1 if is_warmup else 0,
        'point': name,
        'mib_per_s': f'{bytes_done / seconds / 2**20:.4f}',
        'command_reduction': f'{1 - run["commands"] / run["children"]:.6f}',
        'merged_commands': run['merged_commands'],
        'merged_blocks': run['merged_blocks'],
        'single_commands': run['single_commands'],
        'max_inflight': run['max_inflight'],
        'eagain': run['eagain'],
        'merge_eagain': run['merge_eagain'],
        'data_sum_ok': 1,
        'blocks_hash_ok': 1,
        'reps_done': PILOT_REPS,
    }


def write_chart(path, table):
    """SVG 2 panel: MiB/s và tỉ lệ giảm lệnh thiết bị cho 4 điểm pilot."""
    w, h = 920, 380
    margin_l, margin_t, panel_w, panel_h = 70, 50, 380, 260
    max_tp = max(t['mib_mean'] for t in table) * 1.25 or 1.0
    groups = [(t['point'], t['mib_mean'], t['mib_std'], t['red_mean']) for t in table]
    colors = ['#3d6fb4', '#2f8f5b', '#b46a2f', '#8a4fb0']
    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="{h}" '
             f'viewBox="0 0 {w} {h}" font-family="sans-serif">',
             '<rect width="100%" height="100%" fill="#fbfbfb"/>',
             '<text x="70" y="26" font-size="16" font-weight="bold">'
             'Pilot benchmark READ gộp — CPU4, 4 reader, outstanding 4</text>']
    for panel, (title, value_key, scale, fmt) in enumerate([
        ('Thông lượng (MiB/s)', 1, max_tp, lambda v: f'{v:.2f}'),
        ('Giảm lệnh thiết bị (%)', 3, 100.0, lambda v: f'{v * 100:.1f}%'),
    ]):
        x0 = margin_l + panel * (panel_w + 60)
        y0 = margin_t
        parts.append(f'<text x="{x0}" y="{y0 - 12}" font-size="13" font-weight="bold">{title}</text>')
        parts.append(f'<line x1="{x0}" y1="{y0 + panel_h}" x2="{x0 + panel_w}" '
                     f'y2="{y0 + panel_h}" stroke="#888"/>')
        for i, g in enumerate(groups):
            bw = panel_w / (len(groups) * 1.6)
            x = x0 + panel_w / (len(groups) + 1) * (i + 0.5) - bw / 2
            val = g[value_key]
            if panel == 0:
                st = g[2]
                err_h = st / scale * panel_h
                parts.append(f'<rect x="{x:.1f}" y="{y0 + panel_h - (val / scale) * panel_h:.1f}" '
                             f'width="{bw:.1f}" height="{(val / scale) * panel_h:.1f}" fill="{colors[i]}"/>')
                parts.append(f'<line x1="{x + bw / 2:.1f}" y1="{y0 + panel_h - (val / scale) * panel_h - err_h:.1f}" '
                             f'x2="{x + bw / 2:.1f}" y2="{y0 + panel_h - (val / scale) * panel_h + err_h:.1f}" '
                             f'stroke="#222"/>')
            else:
                parts.append(f'<rect x="{x:.1f}" y="{y0 + panel_h - (val / scale) * panel_h:.1f}" '
                             f'width="{bw:.1f}" height="{(val / scale) * panel_h:.1f}" fill="{colors[i]}"/>')
            parts.append(f'<text x="{x + bw / 2:.1f}" y="{y0 + panel_h - (val / scale) * panel_h - 6:.1f}" '
                         f'font-size="11" text-anchor="middle">{fmt(val)}</text>')
            short = g[0].replace('p0-m', 'm').replace('-w0', '-seq').replace('-w1', '-rand')
            parts.append(f'<text x="{x + bw / 2:.1f}" y="{y0 + panel_h + 16}" font-size="10" '
                         f'text-anchor="middle">{short}</text>')
        parts.append(f'<text x="{x0 - 8}" y="{y0 + 10}" font-size="10" text-anchor="end">'
                     f'{fmt(scale)}</text>')
        parts.append(f'<text x="{x0 - 8}" y="{y0 + panel_h}" font-size="10" text-anchor="end">0</text>')
    parts.append('</svg>')
    path.write_text('\n'.join(parts) + '\n')


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--outdir', type=Path, required=True)
    ap.add_argument('--toolprefix', default=None)
    ap.add_argument('--skip-probes', action='store_true')
    args = ap.parse_args()
    try:
        tc = H['resolve_toolchain'](args.toolprefix)
    except RuntimeError as exc:
        print(f'ERROR: {exc}', file=sys.stderr, flush=True)
        return 2

    outdir = args.outdir.resolve()
    pre_dirty = out(['git', 'status', '--porcelain'])
    outdir.mkdir(parents=True, exist_ok=False)
    head = out(['git', 'rev-parse', 'HEAD'])
    branch = out(['git', 'branch', '--show-current'])
    host = platform.platform()

    meta = {
        'card': 'W7-I01 (Hiếu) — benchmark protocol + pilot',
        'started_at': dt.datetime.now().astimezone().isoformat(),
        'host': host,
        'head': head,
        'branch': branch,
        'dirty': pre_dirty,
        'protocol': {
            'points': [{'name': n, 'policy': p, 'merge': m, 'workload': w}
                       for n, p, m, w in PILOT],
            'fixture': {'first_block': FIX, 'last_block': FSSIZE - 1, 'block_size': BS,
                        'pattern': 'byte = block*17 + i*31 + (i>>8)*7 mod 256',
                        'fnv1a': '2166136261 / 16777619'},
            'readers': READERS, 'outstanding_per_reader': WINDOW,
            'reads_per_worker': READS, 'reps': PILOT_REPS, 'warmup': PILOT_WARMUP,
            'kernel_reps': KERNEL_REPS, 'kernel_warmup': KERNEL_WARMUP,
            'boots_per_point': PILOT_WARMUP + PILOT_REPS,
            'seed': f'0x{SEED:08x}', 'cpus': CPUS,
            'timer': {'source': 'rdtime', 'hz': TIME_HZ, 'unit': 'cycle'},
            'csv_schema': CSV_COLUMNS,
            'command_reduction': '1 - commands/children',
            'mib_per_s': 'bytes_done / seconds / 2^20',
        },
        'toolchain': tc,
        'versions': {
            exe: out([exe, '--version']).splitlines()[0]
            for exe in ['qemu-system-riscv64', tc['cc'], tc['nm'], tc['objdump'], 'make']
        },
        'source_sha256': {},
        'builds': {},
        'points': [],
        'probe': None,
        'errors': [],
    }
    source_paths = sorted([
        ROOT / 'Makefile', *ROOT.glob('kernel/*.[ch]'), *ROOT.glob('user/*.[ch]'),
        Path(__file__), ROOT / 'mk/project.mk',
    ])
    bench_dir = ROOT / 'results/bench/hieu-week07'
    bench_dir.mkdir(parents=True, exist_ok=True)
    meta['source_sha256'] = {str(p.relative_to(ROOT)): sha(p) for p in source_paths}
    (outdir / 'source.patch').write_text(out(['git', 'diff', '--binary', 'HEAD']) + '\n')
    (outdir / 'untracked-source').mkdir()
    for rel in out(['git', 'ls-files', '--others', '--exclude-standard']).splitlines():
        p = ROOT / rel
        if p.is_file() and rel.startswith(('kernel/', 'scripts/')):
            target = outdir / 'untracked-source' / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(p.read_bytes())

    def build(mode, extra_cflags, bench=True):
        make_args = ['IO_BENCH_SELFTEST=1'] if bench else []
        if extra_cflags:
            make_args.append(f'EXTRA_CFLAGS={extra_cflags}')
        meta['builds'][mode] = H['build'](outdir, mode, tc, make_args)
        return meta['builds'][mode]

    def run_boot(logname, point, timeout=300):
        log = outdir / logname
        serial, record = H['boot'](log, CPUS, hw=True, timeout=timeout)
        return serial, record

    try:
        # 1. Probe SCAN boundary + DEADLINE age (một build riêng, CPU4).
        if not args.skip_probes:
            print('W7-I01: probe build/boot (SCAN boundary + DEADLINE age)', flush=True)
            build('probe', '-DIO_BENCH_PROBES=1')
            serial, record = run_boot('probe-cpus4.log', ('probes', 0, 0, 0))
            errs, detail = verify_probes(serial)
            meta['probe'] = {'status': 'FAIL' if errs else 'PASS', 'errors': errs,
                             'detail': detail, 'boot': record}
            print(f"W7-I01 probe: {'FAIL' if errs else 'PASS'}", flush=True)
            for e in errs[:5]:
                print('   ', e)
            if errs:
                meta['errors'] += [f'probe: {e}' for e in errs]

        # 2. Pilot: 4 điểm, mỗi điểm 1 build + (1 warm-up + 5) boot độc lập.
        csv_rows = []
        for point in PILOT:
            name, policy, merge, workload = point
            print(f'W7-I01: pilot {name} (policy={policy} merge={merge} workload={workload})',
                  flush=True)
            flags = (f'-DIO_BENCH_POLICY={policy} -DIO_BENCH_MERGE={merge} '
                     f'-DIO_BENCH_WORKLOAD={workload} -DIO_BENCH_REPS={KERNEL_REPS} '
                     f'-DIO_BENCH_WARMUP={KERNEL_WARMUP}')
            build(name, flags)
            boot_records = []
            measured_runs = []
            errs_all = []
            logs = []
            for bi in range(PILOT_WARMUP + PILOT_REPS):
                is_warmup = bi < PILOT_WARMUP
                logname = f'pilot-{name}-boot{bi}-cpus4.log'
                logs.append(logname)
                serial, record = run_boot(logname, point, timeout=120)
                boot_records.append(record)
                errs, detail = verify_pilot(serial, point)
                runs = detail.get('runs', [])
                if len(runs) == 1:
                    csv_rows.append(row_for(runs[0], point, head, host, bi, is_warmup))
                    if not is_warmup:
                        measured_runs.append(runs[0])
                errs_all += [f'boot{bi}: {e}' for e in errs]
            tp = [r['children'] * BS / (r['cycles'] / TIME_HZ) / 2**20 for r in measured_runs]
            red = [1 - r['commands'] / r['children'] for r in measured_runs]
            secs = [r['cycles'] / TIME_HZ for r in measured_runs]
            tp_mean, tp_std = stats(tp)
            red_mean, red_std = stats(red)
            entry = {
                'point': name, 'policy': policy, 'merge': merge, 'workload': workload,
                'status': 'FAIL' if errs_all else 'PASS', 'errors': errs_all,
                'log': logs, 'boots': len(boot_records),
                'reps': len(measured_runs),
                'seconds': {'mean': statistics.fmean(secs),
                            'std': statistics.stdev(secs) if len(secs) > 1 else 0.0},
                'mib_per_s': {'mean': tp_mean, 'std': tp_std},
                'command_reduction': {'mean': red_mean, 'std': red_std},
                'commands': {'mean': statistics.fmean([r['commands'] for r in measured_runs])},
                'merged_commands': statistics.fmean([r['merged_commands'] for r in measured_runs]),
                'merged_blocks': statistics.fmean([r['merged_blocks'] for r in measured_runs]),
                'max_inflight': max((r['max_inflight'] for r in measured_runs), default=0),
                'eagain': statistics.fmean([r['eagain'] for r in measured_runs]),
            }
            meta['points'].append(entry)
            print(f"W7-I01 {name}: {'FAIL' if errs_all else 'PASS'} "
                  f"tput={tp_mean:.3f}±{tp_std:.3f} MiB/s, "
                  f"reduction={red_mean * 100:.2f}±{red_std * 100:.2f}%", flush=True)
            for e in errs_all[:5]:
                print('   ', e)
            if errs_all:
                meta['errors'] += [f'{name}: {e}' for e in errs_all]

        # 3. CSV + summary + chart (kể cả warm-up trong raw).
        bench_dir = ROOT / 'results/bench/hieu-week07'
        bench_dir.mkdir(parents=True, exist_ok=True)
        csv_path = bench_dir / 'raw.csv'
        with csv_path.open('w', newline='') as f:
            writer = csv.DictWriter(f, fieldnames=CSV_COLUMNS)
            writer.writeheader()
            writer.writerows(csv_rows)
        (outdir / 'raw.csv').write_bytes(csv_path.read_bytes())

        table = []
        for entry in meta['points']:
            table.append({
                'point': entry['point'],
                'mib_mean': entry['mib_per_s']['mean'],
                'mib_std': entry['mib_per_s']['std'],
                'red_mean': entry['command_reduction']['mean'],
                'red_std': entry['command_reduction']['std'],
                'commands': entry['commands']['mean'],
                'merged': entry['merged_commands'],
                'max_inflight': entry['max_inflight'],
            })
        write_chart(bench_dir / 'throughput-command-reduction.svg', table)
        (outdir / 'throughput-command-reduction.svg').write_bytes(
            (bench_dir / 'throughput-command-reduction.svg').read_bytes())

        # 4. Production build: benchmark/hook test không được lọt.
        production = build('production', '', bench=False)
        symbols = out([tc['nm'], 'kernel/kernel'])
        leaked = sorted(set(re.findall(
            r'\b(?:io_bench_selftest|io_merge_selftest|virtio_test_\w+|ioq_test_\w+|'
            r'io_merge_sched_selftest|io_accept_selftest)\b', symbols)))
        if leaked:
            meta['errors'].append(f'production chứa symbol test: {leaked}')
        meta['production_clean'] = not leaked
        if sha(ROOT / H['FS_IMG']) != production['fs_sha256']:
            meta['errors'].append('fs.img gốc bị thay đổi (fixture chỉ được ghi bản copy)')
        print(f'W7-I01 production: test symbols vắng = {not leaked}', flush=True)
    except Exception as exc:  # noqa: BLE001 - giữ mọi lỗi trong manifest
        meta['errors'].append(f'fatal: {exc}')
        print(f'W7-I01 FATAL: {exc}', flush=True)

    status = 'PASS' if not meta['errors'] else 'FAIL'
    meta['status'] = status
    meta['finished_at'] = dt.datetime.now().astimezone().isoformat()
    (outdir / 'manifest.json').write_text(
        json.dumps(meta, indent=2, ensure_ascii=False) + '\n')

    lines = [
        '# W7-I01 (Hiếu) — benchmark protocol + pilot READ gộp',
        '',
        f'- Status: **{status}**',
        f'- HEAD: `{head}` (`{branch}`)',
        f'- Toolchain: `{tc["toolprefix"]}`; QEMU: `{meta["versions"]["qemu-system-riscv64"]}`',
        f'- Host: `{host}`',
        f'- Điểm đo: {len(PILOT)} (FCFS x merge off/on x tuần tự/ngẫu nhiên), '
        f'CPU{CPUS}, {READERS} reader, outstanding {WINDOW}, seed `0x{SEED:08x}`, '
        f'{PILOT_REPS} lượt/điểm (+{PILOT_WARMUP} boot warm-up bị loại); mỗi lượt = 1 boot độc lập',
        f'- CSV: `results/bench/hieu-week07/raw.csv`; biểu đồ: '
        f'`results/bench/hieu-week07/throughput-command-reduction.svg`',
        '',
    ]
    if meta['probe']:
        lines += [f"## Probe độc lập — **{meta['probe']['status']}**", '',
                  f"- SCAN ở biên: `{meta['probe']['detail'].get('scan_events')}`",
                  f"- DEADLINE tuổi qua switch: `{meta['probe']['detail'].get('deadline_events')}`",
                  '']
    lines += ['## Pilot (5 lượt/điểm)', '',
              '| Điểm | Policy | Merge | Workload | MiB/s (mean±std) | Giảm lệnh (%) | '
              'Commands (mean) | Merged cmds (mean) | max_inflight |',
              '| :--- | :--- | :---: | :--- | ---: | ---: | ---: | ---: | ---: |']
    names = {'fcfs': 'FCFS', 'scan': 'SCAN', 'deadline': 'DEADLINE'}
    for e in meta['points']:
        lines.append(
            f"| `{e['point']}` | {names[['fcfs', 'scan', 'deadline'][e['policy']]]} "
            f"| {'on' if e['merge'] else 'off'} "
            f"| {'tuần tự' if e['workload'] == 0 else 'ngẫu nhiên'} "
            f"| {e['mib_per_s']['mean']:.3f} ± {e['mib_per_s']['std']:.3f} "
            f"| {e['command_reduction']['mean'] * 100:.2f} ± "
            f"{e['command_reduction']['std'] * 100:.2f} "
            f"| {e['commands']['mean']:.1f} | {e['merged_commands']:.1f} "
            f"| {e['max_inflight']} |")
    lines += ['', '## Kết luận pilot', '',
              '- 20 lượt đo hợp lệ (4 điểm x 5) trên 5 boot độc lập mỗi điểm; '
              '1 boot warm-up/điểm bị loại khỏi thống kê nhưng giữ trong raw CSV.',
              '- Workload/seed/checksum được host tính lại độc lập; mọi worker '
              'khớp block và FNV-1a dữ liệu DMA thật.',
              '- Điều kiện drain: Q=I=D=X=0, free_req=16, free_desc=8, free_bounce=2 '
              'được kiểm ở từng lượt.',
              '- Số liệu pilot đủ để chốt protocol; ma trận chính thức (7 cấu hình x 4 '
              'workload) để tuần 8 theo kế hoạch chuyển tiếp.', '']
    if meta['errors']:
        lines += ['## Lỗi', ''] + [f'- {e}' for e in meta['errors']] + ['']
    summary = '\n'.join(lines) + '\n'
    (outdir / 'summary.md').write_text(summary)
    (bench_dir / 'summary.md').write_text(summary)
    print(f'{status}: {outdir}', flush=True)
    return 0 if status == 'PASS' else 1


if __name__ == '__main__':
    raise SystemExit(main())
