#!/usr/bin/env python3
"""Run sustained scheduler merge against a private, trimmed QEMU image."""
import argparse
import datetime as dt
import json
from pathlib import Path
import platform
import re
import runpy
import sys

ROOT = Path(__file__).resolve().parents[1]
REAL = runpy.run_path(str(ROOT / 'scripts/check-week06-merge-real.py'))
H = REAL['H']


def verify(serial, times, seconds):
    errors = REAL['verify'](serial)
    if 'IO-CAPACITY: block_limit=1996 last_valid=1995 first_outside=1996' not in serial.splitlines():
        errors.append('missing capacity from the device')
    if set(times) != {'START', 'DONE'}:
        errors.append('missing stress start or end timestamp')
        raise RuntimeError('; '.join(errors))
    elapsed = times['DONE'] - times['START']
    if elapsed < seconds:
        errors.append(f'wall time {elapsed:.3f}s shorter than {seconds}s')

    summary = re.search(r'^IO-W7: DONE batches=(\d+) verified=(\d+) commands=(\d+) merged=(\d+) switches=(\d+)$',
                        serial, re.M)
    policy = re.search(r'^IO-W7: POLICIES fcfs=(\d+) scan=(\d+) deadline=(\d+)$', serial, re.M)
    drain = re.search(r'^IO-W7: DRAIN errors=0 released=(\d+) free_req=16 free_desc=8 free_bounce=2$',
                      serial, re.M)
    if not summary or not policy or not drain or 'IO-W7: PASS' not in serial.splitlines():
        errors.append('missing stress summary, policy counts or drain marker')
        raise RuntimeError('; '.join(errors))

    batches, verified, commands, merged, switches = map(int, summary.groups())
    policies = dict(zip(('FCFS', 'SCAN', 'DEADLINE'), map(int, policy.groups())))
    if not (verified == 6 * batches == int(drain[1]) and commands == 3 * batches
            and merged == switches == batches == sum(policies.values()) and min(policies.values()) > 0):
        errors.append('mismatched stress counters')
    progress = re.findall(r'^IO-W7: HEARTBEAT elapsed_s=(\d+) batches=(\d+) checksum_ok=(\d+)$', serial, re.M)
    previous_time = previous_batch = 0
    for raw_time, raw_batch, raw_checksum in progress:
        now, batch, checksum = map(int, (raw_time, raw_batch, raw_checksum))
        if now <= previous_time or batch <= previous_batch or checksum != batch * 6:
            errors.append('heartbeat counters failed to advance')
            break
        previous_time, previous_batch = now, batch
    if seconds >= 60 and (not progress or previous_time < seconds - 60):
        errors.append('missing late heartbeat')
    if errors:
        raise RuntimeError('; '.join(errors))
    return {'elapsed_wall_s': round(elapsed, 3), 'batches': batches, 'verified': verified,
            'commands': commands, 'merged': merged, 'switches': switches,
            'policy_batches': policies, 'heartbeat_count': len(progress)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--seconds', type=int, default=1800)
    parser.add_argument('--cpus', type=int, default=4, choices=(1, 4))
    parser.add_argument('--toolprefix')
    parser.add_argument('--outdir', type=Path, required=True)
    args = parser.parse_args()
    if not 2 <= args.seconds <= 3600:
        parser.error('--seconds must be between 2 and 3600')
    out = args.outdir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    tc = H['resolve_toolchain'](args.toolprefix)
    info = {'source_commit': H['output'](['git', 'rev-parse', 'HEAD']),
            'source_tree_dirty': bool(H['output'](['git', 'status', '--porcelain'])),
            'started': dt.datetime.now().astimezone().isoformat(),
            'host': platform.platform(), 'cpu': platform.machine(),
            'qemu': H['output'](['qemu-system-riscv64', '--version']).splitlines()[0],
            'compiler': H['output']([tc['cc'], '--version']).splitlines()[0],
            'cpus': args.cpus, 'requested_s': args.seconds, 'status': 'FAIL'}

    def show_line(line, timestamp):
        if line.startswith(('IO-W7:', 'IO-CAPACITY:')) or (line.startswith('IO-MSCHED:') and ' PASS' in line):
            print(line, flush=True)
        for marker in ('START', 'DONE'):
            if line.startswith(f'IO-W7: {marker} '):
                times[marker] = timestamp

    times = {}
    try:
        print(f"Week 7 runner | SHA {info['source_commit'][:12]} | QEMU {args.cpus} vCPU", flush=True)
        info['build'] = H['build'](out, 'stress', tc, [
            'IO_MERGE_SCHED_SELFTEST=1', f'EXTRA_CFLAGS=-DIO_MERGE_STRESS_SECONDS={args.seconds}',
        ])
        serial, boot = H['boot'](out / 'serial.log', args.cpus, hw=True, trim_tail_blocks=4,
                                 timeout=args.seconds + 120, on_line=show_line, idle_timeout=90)
        info['boot'] = boot
        info['stress'] = verify(serial, times, args.seconds)
        if H['sha'](ROOT / H['FS_IMG']) != info['build']['fs_sha256']:
            raise RuntimeError('original fs.img changed')
        info['status'] = 'PASS'
        print(f"HOST VERIFIED: {info['stress']['elapsed_wall_s']:.3f}s, {info['stress']['verified']} READs, PASS",
              flush=True)
    except (OSError, RuntimeError) as exc:
        info['error'] = str(exc)
        print(f'HOST FAIL: {exc}', file=sys.stderr)
    finally:
        info['finished'] = dt.datetime.now().astimezone().isoformat()
        (out / 'manifest.json').write_text(json.dumps(info, indent=2) + '\n')
    return 0 if info['status'] == 'PASS' else 1


if __name__ == '__main__':
    raise SystemExit(main())
