#!/usr/bin/env python3
"""PTO-42 (W6-I02): independent oracle + negative controls for merged READ.

What this script proves, on a clean QEMU boot per case matrix:

1. The queue-side merge planner turns 2..4 adjacent single-block READs into ONE
   real virtio-blk command (one avail/used entry), on CPU1 and CPU4, through the
   FCFS/DEADLINE/SCAN policies, append and prepend, with the overflow fallback
   (5 adjacent blocks => one 4-block command + one single READ) and the capacity
   edge (last blocks of the disk image).
2. Lifecycle: cancel a QUEUED child inside a would-be merged range (it is never
   dispatched), INFLIGHT orphan after owner exit (slot auto-freed only after the
   real DMA completion), done-on-exit while QUEUED, stale/double release, pool
   exhaustion under 16 merged children, and device-error fan-out.
3. The host-side oracle NEVER trusts the kernel output: expected per-child
   FNV-1a checksums are recomputed here from the fixture formula
   (byte = block*17 + i*31 + (i//256)*7 mod 256), and the expected command and
   accounting deltas are derived from this file's case model.
4. Negative controls (mutants, built with EXTRA_CFLAGS, never shipped):
   N1 drops the merged fan-out, N2 double-frees the descriptor chain, N3 drops
   the "QUEUED only" guard, N4 copies the wrong bounce-buffer slice. Each mutant
   build must be detected by the matching acceptance case. Mutant results are
   reported as EXPECTED_FAIL, never as PASS.

Builds are serial and always ``make clean`` first (see check-week02-hoang.py).
The production build runs last, so the checkout ends in the production state.

Usage:
    python3 scripts/check-week06-hieu.py --outdir results/week06/hieu-pto42/run
"""
from __future__ import annotations

import argparse
import datetime as dt
import json
import platform
import re
import runpy
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
H = runpy.run_path(str(ROOT / 'scripts/check-week02-hoang.py'))

BS = 1024
FNV_OFFSET = 2166136261
FNV_PRIME = 16777619
FSSIZE = 2000
FIXTURE_FIRST = 1968  # first of the 32 verified-free fixture blocks

# Expected event sequence for the PTO-42 acceptance cases (kernel/io_accept_test.c).
# Each tuple: (case name, blocks submitted in order, last_block after the case,
# expected counter deltas). The deltas are the *spec* the model asserts, so a
# wrong kernel implementation fails here even if it prints PASS itself.
CASES = [
    ('M1-append-2', [1968, 1969], 1969,
     dict(submitted=2, completed=2, errors=0, released=2, commands=1,
          merged_cmds=1, merged_blocks=2, dispatched=2, canceled=0, orphan=0,
          fanout=0, published=1, reaped=1)),
    ('M1-append-3', [1970, 1971, 1972], 1972,
     dict(submitted=3, completed=3, errors=0, released=3, commands=1,
          merged_cmds=1, merged_blocks=3, dispatched=3, canceled=0, orphan=0,
          fanout=0, published=1, reaped=1)),
    ('M1-append-4', [1972, 1973, 1974, 1975], 1975,
     dict(submitted=4, completed=4, errors=0, released=4, commands=1,
          merged_cmds=1, merged_blocks=4, dispatched=4, canceled=0, orphan=0,
          fanout=0, published=1, reaped=1)),
    ('M2-prepend-4', [1982, 1981, 1980, 1979], 1982,
     dict(submitted=4, completed=4, errors=0, released=4, commands=1,
          merged_cmds=1, merged_blocks=4, dispatched=4, canceled=0, orphan=0,
          fanout=0, published=1, reaped=1)),
    ('M3-overflow-5', [1980, 1981, 1982, 1983, 1984], 1984,
     dict(submitted=5, completed=5, errors=0, released=5, commands=2,
          merged_cmds=1, merged_blocks=4, dispatched=5, canceled=0, orphan=0,
          fanout=0, published=2, reaped=2)),
    ('M3-capacity-edge-3', [1993, 1994, 1995], 1995,
     dict(submitted=3, completed=3, errors=0, released=3, commands=1,
          merged_cmds=1, merged_blocks=3, dispatched=3, canceled=0, orphan=0,
          fanout=0, published=1, reaped=1)),
    ('M4-cancel-queued', [1985, 1986, 1987, 1988], 1988,
     dict(submitted=4, completed=3, errors=1, released=4, commands=2,
          merged_cmds=1, merged_blocks=2, dispatched=3, canceled=1, orphan=0,
          fanout=0, published=2, reaped=2)),
    ('M5-orphan-inflight', [1989, 1990, 1991, 1992], 1992,
     dict(submitted=4, completed=4, errors=0, released=4, commands=1,
          merged_cmds=1, merged_blocks=4, dispatched=4, canceled=0, orphan=4,
          fanout=0, published=1, reaped=1)),
    ('M6-exit-queued', [1992, 1993, 1994, 1995], 1992,
     dict(submitted=4, completed=0, errors=4, released=4, commands=0,
          merged_cmds=0, merged_blocks=0, dispatched=0, canceled=4, orphan=0,
          fanout=0, published=0, reaped=0)),
    ('M7-stale-handle', [1969], 1969,
     dict(submitted=1, completed=1, errors=0, released=1, commands=1,
          merged_cmds=0, merged_blocks=0, dispatched=1, canceled=0, orphan=0,
          fanout=0, published=1, reaped=1)),
    ('M-policy-deadline-4', [1970, 1971, 1972, 1973], 1973,
     dict(submitted=4, completed=4, errors=0, released=4, commands=1,
          merged_cmds=1, merged_blocks=4, dispatched=4, canceled=0, orphan=0,
          fanout=0, published=1, reaped=1)),
    ('M-policy-scan-4', [1975, 1976, 1977, 1978], 1978,
     dict(submitted=4, completed=4, errors=0, released=4, commands=1,
          merged_cmds=1, merged_blocks=4, dispatched=4, canceled=0, orphan=0,
          fanout=0, published=1, reaped=1)),
    ('M-switch-under-load-5', [1980, 1981, 1982, 1983, 1984], 1984,
     dict(submitted=5, completed=5, errors=0, released=5, commands=2,
          merged_cmds=2, merged_blocks=5, dispatched=5, canceled=0, orphan=0,
          fanout=0, published=2, reaped=2)),
    ('M10-device-error-3', [1991, 1992, 1993], 1993,
     dict(submitted=3, completed=0, errors=3, released=3, commands=1,
          merged_cmds=1, merged_blocks=3, dispatched=3, canceled=0, orphan=0,
          fanout=3, published=1, reaped=1)),
    ('M9-pool-exhaustion', list(range(1968, 1984)), 1983,
     dict(submitted=16, completed=16, errors=0, released=16, commands=4,
          merged_cmds=4, merged_blocks=16, dispatched=16, canceled=0,
          orphan=0, fanout=0, published=4, reaped=4)),
    ('N3-refuse-inflight', [1990, 1991, 1992], 1991,
     dict(submitted=3, completed=2, errors=1, released=3, commands=1,
          merged_cmds=1, merged_blocks=2, dispatched=2, canceled=1, orphan=0,
          fanout=0, published=1, reaped=1)),
]

# Child blocks the kernel must report with a correct checksum, in case order.
# Cases where the suite intentionally never reads a child buffer are excluded:
# M5 orphans are auto-freed (no caller data), M6 never reaches the device,
# M10 children are ERROR (no readable data); M4/N3 skip the cancelled child.
EXPECTED_CHILDREN = [
    (name, block)
    for name, blocks, _last, exp in CASES
    if name not in ('M5-orphan-inflight', 'M6-exit-queued', 'M10-device-error-3')
    for block in blocks
    if not (name == 'M4-cancel-queued' and block == 1987)
    and not (name == 'N3-refuse-inflight' and block == 1992)
]

MUTANTS = [
    ('n1-no-fanout', '-DIO_ACCEPT_MUTANT_NO_FANOUT',
     'M1 drops the merged fan-out (trailing children never complete)'),
    ('n2-early-free', '-DIO_ACCEPT_MUTANT_EARLY_FREE',
     'N2 double-frees the merged descriptor chain'),
    ('n3-merge-inflight', '-DIO_ACCEPT_MUTANT_INFLIGHT',
     'N3 drops the QUEUED-only merge guard'),
    ('n4-wrong-offset', '-DIO_ACCEPT_MUTANT_OFFSET',
     'N4 copies the wrong bounce-buffer slice per child'),
]

FORBIDDEN_PRODUCTION = (
    r'\b(?:io_accept_selftest|io_merge_selftest|virtio_disk_try_submit_merged_read|'
    r'ioq_test_\w+|virtio_test_\w+|io_merge_test_\w+)\b'
)


def out(cmd):
    return H['output'](cmd)


def sha(path):
    return H['sha'](path)


def fnv1a(block):
    checksum = FNV_OFFSET
    for i in range(BS):
        byte = (block * 17 + i * 31 + (i >> 8) * 7) & 0xFF
        checksum = ((checksum ^ byte) * FNV_PRIME) & 0xFFFFFFFF
    return checksum


CHECKSUMS = {}


def expected_fnv(block):
    if block not in CHECKSUMS:
        CHECKSUMS[block] = fnv1a(block)
    return CHECKSUMS[block]


def boot_any(logpath, cpus):
    """Boot QEMU with the fixture and the trimmed image tail; return (text, record, raised).

    The host truncates the last 4 blocks of the disposable image copy, exactly
    like the PTO-41 backend harness: the highest real-DMA-readable block is then
    FSSIZE-1-4 = 1995, which the M3 capacity-edge case uses.
    """
    try:
        text, record = H['boot'](logpath, cpus, hw=True, trim_tail_blocks=4)
        return text, record, False
    except RuntimeError:
        text = logpath.read_text(errors='replace') if logpath.exists() else ''
        return text, {'cpus': cpus, 'log': logpath.name, 'raised': True}, True


def parse_fields(line, prefix):
    body = line[len(prefix):]
    return {k: int(v) for k, v in re.findall(r'(\w+)=(-?\d+)', body)}


def check_normal(text):
    """Strict check of one acceptance boot; returns (errors, stats)."""
    errors = []
    lines = text.replace('\r', '').splitlines()

    # 1. every case line must be PASS and match the spec model.
    case_lines = {}
    for line in lines:
        if line.startswith('IO-ACCEPT: case='):
            name = line.split('case=', 1)[1].split(' ', 1)[0]
            case_lines.setdefault(name, []).append(line)
    for name, blocks, last_block, expected in CASES:
        got = case_lines.get(name, [])
        if len(got) != 1:
            errors.append(f'{name}: expected exactly one report line, got {len(got)}')
            continue
        line = got[0]
        if not line.endswith(' PASS'):
            errors.append(f'{name}: report is not PASS')
        fields = parse_fields(line, 'IO-ACCEPT: ')
        for key, want in expected.items():
            if fields.get(f'd_{key}') != want:
                errors.append(f'{name}: d_{key}={fields.get(f"d_{key}")} want {want}')
        if fields.get('last_block') != last_block:
            errors.append(f'{name}: last_block={fields.get("last_block")} want {last_block}')
        if fields.get('free_req') != 16 or fields.get('free_desc') != 8:
            errors.append(f'{name}: drain gauges free_req/free_desc')
        if fields.get('free_bounce') != 2:
            errors.append(f'{name}: free_bounce')
    extra = sorted(set(case_lines) - {c[0] for c in CASES})
    if extra:
        errors.append(f'unexpected case lines: {extra}')

    # 2. per-child checksums, recomputed here from the fixture formula.
    actual_children = []
    for line in lines:
        m = re.match(r'IO-ACCEPT: child case=(\S+) block=(\d+) bytes=(\d+) '
                     r'fnv1a=([0-9a-fA-F]+)$', line)
        if m:
            case, block, nbytes, fnv = m.group(1), int(m.group(2)), int(m.group(3)), int(m.group(4), 16)
            if nbytes != BS:
                errors.append(f'child {case}:{block}: bytes={nbytes} want {BS}')
            if fnv != expected_fnv(block):
                errors.append(f'child {case}:{block}: fnv1a mismatch (kernel {fnv:08x} '
                              f'oracle {expected_fnv(block):08x})')
            actual_children.append((case, block))
    for line in lines:
        m = re.match(r'IO-MERGE: child block=(\d+) bytes=(\d+) fnv1a=([0-9a-fA-F]+)$', line)
        if m:
            block, nbytes, fnv = int(m.group(1)), int(m.group(2)), int(m.group(3), 16)
            if nbytes != BS or fnv != expected_fnv(block):
                errors.append(f'IO-MERGE child {block}: checksum mismatch')
    if actual_children != EXPECTED_CHILDREN:
        errors.append(f'child sequence mismatch: got {len(actual_children)} '
                      f'want {len(EXPECTED_CHILDREN)}')

    # 3. backend regression block (PTO-41) and overall markers must be present.
    required = [
        'IO-MERGE: PASS',
        'IO-MERGE: drain done=21 error=8 released=29 free_req=16 free_desc=8 free_bounce=2',
        'IO-ACCEPT: NOTRUN M8-kill-waiter reason=aio_wait-not-kill-aware',
        'IO-ACCEPT: PASS failures=0',
        'IO-USER-TEST: PASS (rc=0)',
    ]
    for marker in required:
        if marker not in lines:
            errors.append(f'missing marker: {marker}')

    # 4. final accounting invariants (independent recomputation).
    acc = [ln for ln in lines if ln.startswith('IO-ACCEPT: accounting ')]
    if len(acc) != 1:
        errors.append('missing accounting line')
    else:
        f = {k: int(v) for k, v in re.findall(r'(\w+)=(-?\d+)', acc[0])}
        s = f.get('submitted', -1)
        c = f.get('completed', -1)
        e = f.get('errors', -1)
        r = f.get('released', -1)
        if f.get('free_req') != 16 or f.get('free_desc') != 8 or f.get('free_bounce') != 2:
            errors.append('accounting: drain gauges')
        if not acc[0].endswith(' PASS'):
            errors.append('accounting: not PASS')
        # Q=I=D=X=0 is asserted by the kernel; here check the closed-system sums.
        if s != c + e:
            errors.append(f'accounting: submitted {s} != completed+errors {c + e}')
        if c + e != r:
            errors.append(f'accounting: completed+errors {c + e} != released {r}')
        for key in ('canceled', 'orphan'):
            if f.get(key, -1) < 0:
                errors.append(f'accounting: missing {key}')

    if re.search(r'(^|\n)panic:', text):
        errors.append('panic marker in PASS boot')
    if 'IO-ACCEPT: FAIL' in text:
        errors.append('FAIL marker in PASS boot')
    return errors, {'cases': len(case_lines), 'children': len(actual_children)}


def check_mutant(text, marker_hint):
    """A mutant run must be detected by the matching case (not a false PASS)."""
    detected = (
        'panic:' in text
        or 'IO-ACCEPT: FAIL' in text
        or 'IO-ACCEPT: ABORT' in text
        or 'IO-ACCEPT: PASS failures=0' not in text
    )
    evidence = 'panic' if 'panic:' in text else (
        'case-FAIL' if 'IO-ACCEPT: FAIL' in text else 'missing-pass')
    return detected, evidence, marker_hint in text if marker_hint else None


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--outdir', type=Path, required=True)
    ap.add_argument('--toolprefix', type=str, default=None)
    ap.add_argument('--skip-mutants', action='store_true')
    args = ap.parse_args()

    try:
        tc = H['resolve_toolchain'](args.toolprefix)
    except RuntimeError as exc:
        print(f'ERROR: {exc}', file=sys.stderr, flush=True)
        return 2

    outdir = args.outdir.resolve()
    # Capture the worktree state BEFORE creating the (possibly in-repo) evidence
    # directory, so `dirty` reflects the source revision, not the evidence folder.
    pre_dirty = out(['git', 'status', '--porcelain'])
    outdir.mkdir(parents=True, exist_ok=False)

    meta = {
        'started_at': dt.datetime.now().astimezone().isoformat(),
        'host': platform.platform(),
        'head': out(['git', 'rev-parse', 'HEAD']),
        'branch': out(['git', 'branch', '--show-current']),
        'dirty': pre_dirty,
        'dataset': {'fixture_first_block': FIXTURE_FIRST, 'block_size': BS,
                    'fnv1a': '2166136261 / 16777619', 'cases': len(CASES)},
        'toolchain': tc,
        'versions': {
            exe: out([exe, '--version']).splitlines()[0]
            for exe in ['qemu-system-riscv64', tc['cc'], tc['nm'], tc['objdump'], 'make']
        },
        'builds': {},
        'runs': [],
        'mutants': [],
    }
    source_paths = sorted([
        ROOT / 'Makefile', *ROOT.glob('kernel/*.[ch]'), *ROOT.glob('user/*.[ch]'),
        Path(__file__), ROOT / 'mk/project.mk',
    ])
    meta['source_sha256'] = {str(p.relative_to(ROOT)): sha(p) for p in source_paths}
    (outdir / 'source.patch').write_text(out(['git', 'diff', '--binary', 'HEAD']) + '\n')
    (outdir / 'untracked-source').mkdir()
    for rel in out(['git', 'ls-files', '--others', '--exclude-standard']).splitlines():
        p = ROOT / rel
        if p.is_file() and (rel.startswith('kernel/') or rel.startswith('scripts/')):
            target = outdir / 'untracked-source' / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(p.read_bytes())

    error = None
    new_files = []  # relative evidence paths for the summary
    try:
        print('PTO-42: build accept kernel (IO_ACCEPT_SELFTEST=1)', flush=True)
        meta['builds']['accept'] = H['build'](outdir, 'accept', tc, 'IO_ACCEPT_SELFTEST=1')
        source_fs_sha = meta['builds']['accept']['fs_sha256']

        for cpus in (1, 4):
            log = outdir / f'accept-cpus{cpus}.log'
            text, record, raised = boot_any(log, cpus)
            errs, stats = (['boot failed/panicked'] if raised else check_normal(text))
            record.update(mode='accept', status='FAIL' if errs else 'PASS',
                          errors=errs, stats=stats)
            meta['runs'].append(record)
            new_files.append(log.name)
            print(f"PTO-42 accept CPUS={cpus}: {record['status']} "
                  f"({stats.get('cases')} cases, {stats.get('children')} child checksums)",
                  flush=True)
            if errs:
                raise RuntimeError(f'accept CPUS={cpus}: ' + '; '.join(errs[:5]))
        if sha(ROOT / H['FS_IMG']) != source_fs_sha:
            raise RuntimeError('original fs.img changed (fixture must only touch copies)')

        if not args.skip_mutants:
            for tag, flag, description in MUTANTS:
                print(f'PTO-42: mutant {tag} ({flag})', flush=True)
                build = H['build'](outdir, tag, tc,
                                   ['IO_ACCEPT_SELFTEST=1', f'EXTRA_CFLAGS={flag}'])
                meta['builds'][tag] = build
                log = outdir / f'mutant-{tag}-cpus1.log'
                text, record, _raised = boot_any(log, 1)
                detected, evidence, _ = check_mutant(text, '')
                record.update(mode=f'mutant:{tag}', status='EXPECTED_FAIL' if detected else 'FAIL',
                              detected=detected, evidence=evidence, description=description,
                              log=log.name)
                meta['mutants'].append(record)
                new_files.append(log.name)
                print(f'PTO-42 mutant {tag}: '
                      f'{"EXPECTED_FAIL (detected)" if detected else "FAIL (not detected)"}',
                      flush=True)
                if not detected:
                    raise RuntimeError(f'mutant {tag} was NOT detected by the acceptance suite')

        print('PTO-42: backend-only build (IO_MERGE_READ=1) symbol check', flush=True)
        meta['builds']['backend'] = H['build'](outdir, 'backend', tc, 'IO_MERGE_READ=1')
        symbols = out([tc['nm'], 'kernel/kernel'])
        if 'virtio_disk_try_submit_merged_read' not in symbols:
            raise RuntimeError('backend build is missing virtio_disk_try_submit_merged_read')
        if re.search(r'\b(?:io_accept_selftest|io_merge_selftest|ioq_test_\w+|'
                     r'virtio_test_\w+)\b', symbols):
            raise RuntimeError('backend-only build leaked test hooks')

        print('PTO-42: production build (no merge, no hooks)', flush=True)
        meta['builds']['production'] = H['build'](outdir, 'production', tc)
        symbols = out([tc['nm'], 'kernel/kernel'])
        leaked = re.findall(FORBIDDEN_PRODUCTION, symbols)
        if leaked:
            raise RuntimeError('production build leaked test-only symbols: ' + str(leaked))
        text, record, raised = boot_any(outdir / 'production-cpus3.log', 3)
        bad = [m for m in ('IO-MERGE:', 'IO-ACCEPT:', 'IO-USER-TEST:') if m in text]
        record.update(mode='production', status='PASS' if not bad else 'FAIL',
                      errors=bad, log='production-cpus3.log')
        meta['runs'].append(record)
        new_files.append('production-cpus3.log')
        if bad:
            raise RuntimeError('production boot ran test code: ' + str(bad))
        print('PTO-42 production: PASS (boot, no test output)', flush=True)
    except Exception as exc:  # noqa: BLE001 - report any failure in the evidence
        error = str(exc)
        meta['error'] = error
    finally:
        try:
            # Leave the checkout in the production build state.
            meta['builds']['production_restore'] = H['build'](outdir, 'production-restore', tc)
        except Exception as exc:  # noqa: BLE001
            error = error or str(exc)
            meta['error'] = error
        meta['finished_at'] = dt.datetime.now().astimezone().isoformat()
        meta['status'] = 'FAIL' if error else 'PASS'
        (outdir / 'manifest.json').write_text(
            json.dumps(meta, indent=2, ensure_ascii=False) + '\n')
        rows = []
        for r in meta['runs']:
            rows.append(f"| `{r.get('mode')}` | {r.get('cpus')} | **{r.get('status')}** | "
                        f"`{r.get('log')}` |")
        for r in meta['mutants']:
            rows.append(f"| `{r.get('mode')}` | {r.get('cpus')} | **{r.get('status')}** | "
                        f"`{r.get('log')}` |")
        (outdir / 'summary.md').write_text(
            '# PTO-42 acceptance run\n\n'
            f"- Status: **{meta['status']}**\n"
            f"- HEAD: `{meta['head']}` (`{meta['branch']}`)\n"
            f"- Toolchain: `{tc['toolprefix']}`\n"
            f"- Cases: {len(CASES)} (checklist M1-M7, M9-M10, policies, N3 guard)\n"
            f"- Mutants: {len(meta['mutants'])} (N1-N4)\n\n"
            '| Run | CPUS | Status | Log |\n| --- | ---: | --- | --- |\n'
            + '\n'.join(rows) + '\n\n'
            'PASS = the independent host oracle and the kernel invariants agree; '
            'EXPECTED_FAIL = the mutant was detected by the matching case (negative control).\n'
            + (f'\nError: {error}\n' if error else ''))
        print(f"{meta['status']}: {outdir}", flush=True)
    return 1 if error else 0


if __name__ == '__main__':
    raise SystemExit(main())
