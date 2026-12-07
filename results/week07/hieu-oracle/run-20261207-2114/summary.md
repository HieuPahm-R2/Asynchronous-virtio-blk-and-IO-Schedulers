# PTO-42 acceptance run

- Status: **PASS**
- HEAD: `1eb9d7937195c24e92a42501ef319a1214542911` (`week7/hieu-oracle-benchmark`)
- Toolchain: `riscv64-linux-gnu-`
- Cases: 16 (checklist M1-M7, M9-M10, policies, N3 guard)
- Mutants: 4 (N1-N4)

| Run | CPUS | Status | Log |
| --- | ---: | --- | --- |
| `accept` | 1 | **PASS** | `accept-cpus1.log` |
| `accept` | 4 | **PASS** | `accept-cpus4.log` |
| `production` | 3 | **PASS** | `production-cpus3.log` |
| `mutant:n1-no-fanout` | 1 | **EXPECTED_FAIL** | `mutant-n1-no-fanout-cpus1.log` |
| `mutant:n2-early-free` | 1 | **EXPECTED_FAIL** | `mutant-n2-early-free-cpus1.log` |
| `mutant:n3-merge-inflight` | 1 | **EXPECTED_FAIL** | `mutant-n3-merge-inflight-cpus1.log` |
| `mutant:n4-wrong-offset` | 1 | **EXPECTED_FAIL** | `mutant-n4-wrong-offset-cpus1.log` |

PASS = the independent host oracle and the kernel invariants agree; EXPECTED_FAIL = the mutant was detected by the matching case (negative control).
