"""Oracle cho PTO-40 (Lợi, tuần 6): command/child trong queue + gộp READ (D24).

Quy tắc lấy từ docs/week06/queue-merge-contract.md (D24), không đọc code C và
KHÔNG lấy trace kernel làm đáp án:

D24.1 Queue giữ đúng một entry / command. Command = 1..4 block liền kề, mỗi
      block là một child (request có handle). Khóa command = child cũ nhất:
      min_seq (FCFS/tie) và t_enqueue cũ nhất (DEADLINE). Hàng xếp theo min_seq.
D24.2 Gộp chỉ khi bật (max 2..4), chỉ READ QUEUED, block mới = end+1 (append)
      hoặc start-1 (prepend), block < cap, command chưa đủ max. Duyệt theo thứ
      tự hàng (command cũ thắng). Block trùng/chồng lấn -> command riêng. Không
      nối hai command với nhau.
D24.3 FCFS: đầu hàng. SCAN: vị trí UP = start, DOWN = end; command chứa head đi
      trước; head sau dispatch = end (UP) / start (DOWN). DEADLINE: expired theo
      child cũ nhất, POSITION theo start thấp nhất, FIFO = đầu hàng.
D24.4 Gỡ child QUEUED: block đầu/cuối -> thu hẹp; giữa -> tách 2 command; mỗi
      phần khóa lại theo child cũ nhất của nó.
D24.5 Lệnh gộp bị EAGAIN -> gửi child cũ nhất dạng READ đơn (fallback, gỡ như
      D24.4); vẫn EAGAIN -> dừng, không commit.
D24.6 dispatched đếm child; commands_dispatched đếm command.
SCAN/DEADLINE/SWITCH còn lại giữ nguyên D13-D16, D21, D22.

Driver giả giống kernel/io_queue_merge_test.c: 2 chain, lệnh gộp cần thêm 1
bounce (mặc định 2); completion lấy chain chỉ số cao nhất đang bận.
MOCK: không nói gì về DMA thật, seek hay latency.

Dùng:
    python3 tests/cases/ioq_merge.py           # in expected từng ca
    python3 tests/cases/ioq_merge.py LOG       # chấm một serial log
"""
from __future__ import annotations

import re
import sys

FSSIZE = 2000
UP, DOWN = 1, -1
FCFS, SCAN, DL = 0, 1, 2
VALID = (FCFS, SCAN, DL)
EXPIRE, BATCH = 50, 4
RSN_NONE, RSN_EXP, RSN_POS, RSN_FIFO = 0, 1, 2, 3
CHAINS, BOUNCE, MAXB = 2, 2, 4
M32 = 0xFFFFFFFF
CLOCK0 = 1000


def A(b): return ("ADD", b)
def T(n): return ("TICK", n)
def C(n): return ("CAP", n)
def B(n): return ("BNC", n)
def SW(p): return ("SW", p)
def X(i): return ("CANCEL", i)
def MG(n): return ("MERGE", n)
def MC(n): return ("MCAP", n)
DN = ("DONE", 0)
SN = ("SNAP", 0)
DR = ("DRAIN", 0)

# Fixture: phải giống hệt m_cases[] trong kernel/io_queue_merge_test.c.
MERGE_CASES = [
    ("mg-off", FCFS, 0, UP, [C(0), A(10), A(11), A(12), SN, C(2), DR]),
    ("mg-append2", FCFS, 0, UP, [MG(2), C(0), A(10), A(11), SN, C(2), DR]),
    ("mg-prepend", FCFS, 0, UP, [MG(4), C(0), A(21), A(20), SN, C(2), DR]),
    ("mg-limit2", FCFS, 0, UP, [MG(2), C(0), A(30), A(31), A(32), A(33), SN, C(2), DR]),
    ("mg-limit4", FCFS, 0, UP, [MG(4), C(0), A(40), A(41), A(42), A(43), A(44), SN, C(2), DR]),
    ("mg-gap", FCFS, 0, UP, [MG(4), C(0), A(40), A(42), A(41), SN, C(2), DR]),
    ("mg-overlap", FCFS, 0, UP, [MG(4), C(0), A(50), A(51), A(50), SN, C(2), DR]),
    ("mg-cap", FCFS, 0, UP, [MG(4), MC(1996), C(0), A(1994), A(1995), A(1996), A(1997), SN,
                             MC(FSSIZE), A(1998), A(1999), SN, C(2), DR]),
    ("mg-cancel-mid", FCFS, 0, UP, [MG(4), C(0), A(60), A(61), A(62), X(1), SN, C(2), DR]),
    ("mg-cancel-end", FCFS, 0, UP, [MG(4), C(0), A(70), A(71), A(72), A(73), X(0), X(3), SN,
                                    C(2), DR]),
    ("mg-cancel-rekey", FCFS, 0, UP, [MG(4), C(0), A(81), A(90), A(80), SN, X(0), SN, C(1), DR]),
    ("mg-fallback", FCFS, 0, UP, [MG(4), C(0), B(0), A(100), A(101), C(1), SN, B(2), DR]),
    ("mg-fallback-mid", FCFS, 0, UP, [MG(4), C(0), B(0), A(111), A(110), A(112), C(1), SN, DR]),
    ("mg-eagain", FCFS, 0, UP, [MG(4), C(0), A(120), A(121), SN, C(1), A(5), DN, DR]),
    ("mg-scan-up", SCAN, 40, UP, [MG(4), C(0), A(70), A(71), A(20), A(21), A(39), A(40), A(41),
                                  A(90), SN, C(1), DR]),
    ("mg-scan-down", SCAN, 40, DOWN, [MG(4), C(0), A(30), A(31), A(10), A(60), A(61), SN, C(1),
                                      DR]),
    ("mg-dl-age", DL, 0, UP, [MG(4), C(0), A(200), T(60), A(10), A(201), SN, C(1), DR]),
    ("mg-dl-batch", DL, 0, UP, [MG(2), C(0), A(900), A(50), A(51), A(40), A(41), A(30), A(31),
                                A(20), A(21), A(10), A(11), C(1), DR]),
    ("mg-switch", FCFS, 0, UP, [MG(4), C(0), A(300), A(301), A(100), A(101), A(500), A(501),
                                A(502), C(1), SW(SCAN), SN, DN, SW(DL), T(60), DN, SW(FCFS), DR]),
    ("mg-saturate", FCFS, 0, UP, [MG(4), C(0)] + [A(400 + i) for i in range(16)] +
     [SN, C(2), DR]),
]

CHECKS = ["cmd-invariants", "commit-matches-trace", "drain-each-once", "age-seq-gen-kept",
          "driver-contract"]


def s32(x):
    x &= M32
    return x - (1 << 32) if x >= 1 << 31 else x


class Model:
    def __init__(self, policy, head, direction):
        self.policy, self.head, self.dir = policy, head, direction
        self.now = CLOCK0
        self.reqs = []          # [blk, seq, t]
        self.cmds = []          # list[list[id]] theo block tăng dần; hàng xếp theo min_seq
        self.next_seq = 1
        self.merge_max, self.cap = 1, FSSIZE
        self.chains = [None] * CHAINS
        self.chain_cap, self.bounce_cap = CHAINS, BOUNCE
        self.batch = self.epoch = 0
        self.last, self.has_last = 0, False
        self.ev, self.subs, self.snaps = [], [], []
        self.cnt = dict(disp=0, cmds=0, mc=0, mb=0, app=0, pre=0, split=0, fb=0, meg=0, rm=0,
                        eagain=0)

    # ---- khóa command ----
    def start(self, c): return self.reqs[c[0]][0]
    def end(self, c): return self.reqs[c[-1]][0]
    def mseq(self, c): return min(self.reqs[i][1] for i in c)

    def mt(self, c):
        best = None
        for i in c:
            t = self.reqs[i][2]
            if best is None or s32(t - best) < 0:
                best = t
        return best

    def insert(self, c):
        self.cmds.append(c)
        self.cmds.sort(key=self.mseq)

    # ---- enqueue / gỡ ----
    def add(self, blk):
        rid = len(self.reqs)
        self.reqs.append([blk, self.next_seq, self.now])
        self.next_seq += 1
        if self.merge_max >= 2 and blk < self.cap:
            for c in self.cmds:
                if len(c) >= self.merge_max:
                    continue
                if self.end(c) + 1 == blk:
                    c.append(rid)
                    self.cnt["app"] += 1
                    return
                if blk + 1 == self.start(c):
                    c.insert(0, rid)
                    self.cnt["pre"] += 1
                    return
        self.insert([rid])

    def detach(self, rid):
        c = next(c for c in self.cmds if rid in c)
        self.cmds.remove(c)
        k = c.index(rid)
        left, right = c[:k], c[k + 1:]
        if left and right:
            self.cnt["split"] += 1
        for part in (left, right):
            if part:
                self.insert(part)

    # ---- policy ----
    def pos(self, c, d): return self.start(c) if d == UP else self.end(c)

    def nearest(self, d):
        best = None
        for c in self.cmds:
            p = self.pos(c, d)
            if d == UP and p > self.head and (best is None or p < self.pos(best, d)):
                best = c
            if d == DOWN and p < self.head and (best is None or p > self.pos(best, d)):
                best = c
        return best

    def pick(self):
        """-> (cmd, newdir, boundary, reason)"""
        if not self.cmds:
            return None, self.dir, False, RSN_NONE
        if self.policy == FCFS:
            return self.cmds[0], self.dir, False, RSN_NONE
        if self.policy == SCAN:
            for c in self.cmds:
                if self.start(c) <= self.head <= self.end(c):
                    return c, self.dir, False, RSN_NONE
            c = self.nearest(self.dir)
            if c is not None:
                return c, self.dir, False, RSN_NONE
            nd = -self.dir
            return self.nearest(nd), nd, True, RSN_NONE
        exp = [c for c in self.cmds if s32(self.now - self.mt(c)) >= EXPIRE]
        if exp:
            best = exp[0]
            for c in exp[1:]:
                if s32(self.mt(c) - self.mt(best)) < 0:
                    best = c
            return best, self.dir, False, RSN_EXP
        if self.batch >= BATCH:
            return self.cmds[0], self.dir, False, RSN_FIFO
        best = self.cmds[0]
        for c in self.cmds[1:]:
            if self.start(c) < self.start(best):
                best = c
        return best, self.dir, False, RSN_POS

    # ---- driver giả ----
    def free_chain(self):
        for i in range(min(CHAINS, self.chain_cap)):
            if self.chains[i] is None:
                return i
        return None

    def drv_single(self, rid):
        s = self.free_chain()
        if s is None:
            return False
        self.chains[s] = [rid]
        self.subs.append([rid])
        return True

    def drv_merged(self, c):
        s = self.free_chain()
        busy = sum(1 for x in self.chains if x is not None and len(x) >= 2)
        if s is None or busy >= self.bounce_cap:
            return False
        self.chains[s] = list(c)
        self.subs.append(list(c))
        return True

    def dispatch(self):
        while True:
            c, nd, bnd, rsn = self.pick()
            if c is None:
                return
            single, fb = None, 0
            if len(c) == 1:
                single = c[0]
                ok = self.drv_single(single)
            else:
                ok = self.drv_merged(c)
                if not ok:
                    self.cnt["meg"] += 1
                    single = min(c, key=lambda i: self.reqs[i][1])
                    fb = 1
                    ok = self.drv_single(single)
            if not ok:
                self.cnt["eagain"] += 1
                return
            if bnd:
                self.ev.append(f"EV B bnd={FSSIZE - 1 if self.dir == UP else 0} hb={self.head} "
                               f"ha={self.head} db={self.dir} da={nd} ep={self.epoch}")
                self.dir = nd
            if single is not None:
                seq, blk, n, last = self.reqs[single][1], self.reqs[single][0], 1, \
                    self.reqs[single][0]
                self.detach(single)
                if fb:
                    self.cnt["fb"] += 1
            else:
                seq, blk, n = self.mseq(c), self.start(c), len(c)
                last = self.end(c) if self.dir == UP else self.start(c)
                self.cmds.remove(c)
                self.cnt["mc"] += 1
                self.cnt["mb"] += n
            hb, db = self.head, self.dir
            if self.policy == SCAN:
                self.head = last
            if self.policy == DL:
                self.batch = self.batch + 1 if rsn == RSN_POS else 0
            self.last, self.has_last = last, True
            self.ev.append(f"EV D pol={self.policy} rsn={rsn} seq={seq} blk={blk} n={n} fb={fb} "
                           f"hb={hb} ha={self.head} db={db} da={self.dir} bat={self.batch} "
                           f"ep={self.epoch}")
            self.cnt["disp"] += n
            self.cnt["cmds"] += 1

    def complete(self):
        for s in range(CHAINS - 1, -1, -1):
            if self.chains[s] is not None:
                self.chains[s] = None
                self.dispatch()
                return

    def switch(self, p):
        if p not in VALID or p == self.policy:
            return
        old, hb = self.policy, self.head
        if p == SCAN:
            self.head = self.last if self.has_last else 0
            self.dir = UP
        if p == DL:
            self.batch = 0
        self.policy = p
        self.epoch += 1
        self.ev.append(f"EV S old={old} new={p} hb={hb} ha={self.head} da={self.dir} "
                       f"bat={self.batch} ep={self.epoch}")

    def snap(self):
        out = []
        for k, c in enumerate(self.cmds):
            out.append(f"Q k={k} start={self.start(c)} n={len(c)} mseq={self.mseq(c)} "
                       f"mt={self.mt(c)} ch={','.join(map(str, c))}")
        count = sum(len(c) for c in self.cmds)
        out.append(f"QEND ncmd={len(self.cmds)} count={count}")
        self.snaps += out


def simulate(case):
    name, policy, head, direction, ops = case
    m = Model(policy, head, direction)
    for op, arg in ops:
        if op == "ADD":
            m.add(arg)
            m.dispatch()
        elif op == "TICK":
            m.now = (m.now + arg) & M32
        elif op == "CAP":
            m.chain_cap = arg
            m.dispatch()
        elif op == "BNC":
            m.bounce_cap = arg
            m.dispatch()
        elif op == "DONE":
            m.complete()
        elif op == "SW":
            m.switch(arg)
        elif op == "CANCEL":
            m.detach(arg)
            m.cnt["rm"] += 1
        elif op == "MERGE":
            m.merge_max = arg
        elif op == "MCAP":
            m.cap = arg
        elif op == "SNAP":
            m.snap()
        elif op == "DRAIN":
            m.chain_cap, m.bounce_cap = CHAINS, BOUNCE
            m.dispatch()
            for _ in range(100):
                if all(x is None for x in m.chains):
                    break
                m.complete()
    subs = [f"SUB k={k} n={len(s)} ch={','.join(map(str, s))}" for k, s in enumerate(m.subs)]
    c = m.cnt
    cnt = (f"CNT disp={c['disp']} cmds={c['cmds']} mc={c['mc']} mb={c['mb']} app={c['app']} "
           f"pre={c['pre']} split={c['split']} fb={c['fb']} meg={c['meg']} rm={c['rm']} "
           f"eagain={c['eagain']}")
    return {"snaps": m.snaps, "subs": subs, "ev": m.ev, "cnt": cnt, "nev": len(m.ev)}


def lines_for(text, name):
    pre = f"IOQMERGE {name} "
    return [ln[len(pre):].strip() for ln in text.replace("\r", "").splitlines()
            if ln.startswith(pre)]


def check(text):
    """Trả danh sách lỗi; rỗng = PASS."""
    errors = []
    if not re.search(r"^IOQMERGE DONE fail=0\s*$", text, re.M):
        errors.append("thiếu 'IOQMERGE DONE fail=0' (kernel FAIL, panic hoặc chưa chạy)")
    if not re.search(r"^IOQMERGE mg-config CHK einval-no-change PASS", text, re.M):
        errors.append("mg-config: thiếu CHK einval-no-change PASS")
    for case in MERGE_CASES:
        name = case[0]
        got = lines_for(text, name)
        if not got:
            errors.append(f"{name}: không có output")
            continue
        for chk in CHECKS:
            if f"CHK {chk} PASS" not in got:
                errors.append(f"{name}: CHK {chk} không PASS")
        exp = simulate(case)
        gq = [g for g in got if g.startswith("Q ") or g.startswith("QEND")]
        gs = [g for g in got if g.startswith("SUB ")]
        ge = [g for g in got if g.startswith("EV ")]
        gc = [g for g in got if g.startswith("CNT ")]
        for label, e, g in (("command", exp["snaps"], gq), ("submit", exp["subs"], gs),
                            ("trace", exp["ev"], ge), ("counter", [exp["cnt"]], gc)):
            if e != g:
                for i in range(max(len(e), len(g))):
                    ei = e[i] if i < len(e) else "<hết>"
                    gi = g[i] if i < len(g) else "<hết>"
                    if ei != gi:
                        errors.append(f"{name}: {label}[{i}] expected '{ei}' got '{gi}'")
                        break
        if f"END n={exp['nev']}" not in got:
            errors.append(f"{name}: END n khác {exp['nev']}")
    return errors


def main():
    if len(sys.argv) > 1:
        text = open(sys.argv[1], errors="replace").read()
        errs = check(text)
        for e in errs:
            print("FAIL:", e)
        print("PASS" if not errs else f"FAIL ({len(errs)})")
        return 0 if not errs else 1
    for case in MERGE_CASES:
        exp = simulate(case)
        print(f"== {case[0]}")
        for ln in exp["snaps"] + exp["subs"] + exp["ev"] + [exp["cnt"]]:
            print("  " + ln)
    return 0


if __name__ == "__main__":
    sys.exit(main())
